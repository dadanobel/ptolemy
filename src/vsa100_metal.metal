// SPDX-License-Identifier: GPL-2.0-or-later
// The VSA-100 pipeline on the GPU: one pipeline for every state. A batch is one instanced draw, an instance a
// triangle; the vertex function spans the triangle (pt_vsa_tri_corner), the fragment function runs
// pt_vsa100_pipe.h on each of them with the words of both buffers read from the attachments, in the order of the
// triangles, and with the card's memory, which the texture units read their texels from.
// tools/build-optics.sh puts this file behind pt_vsa100_pipe.h into the string vsa100_metal.mm compiles.
#include <metal_stdlib>
using namespace metal;
#include "pt_vsa100_pipe.h"

// the records lie in the buffers as the model wrote them (vsa100_gpu.c asserts the same sizes)
static_assert(sizeof(PtVsaTri) == 328 && sizeof(PtVsaState) == 412 && sizeof(PtVsaTmuTable) == 1120,
              "the records of a batch are shared with the CPU");

struct PtVsaTarget {
    uint width, rows; // of the attachments
};
struct PtVsaCorner {
    float4 position [[position]];
    uint triangle [[flat]];
};
struct PtVsaWords {
    uint color [[color(0)]];
    uint aux [[color(1)]];
};

vertex PtVsaCorner pt_vsa_corner(uint corner [[vertex_id]], uint triangle [[instance_id]],
                                 const device PtVsaTri *tris [[buffer(0)]],
                                 const device PtVsaState *states [[buffer(1)]],
                                 constant PtVsaTarget &target [[buffer(2)]]) {
    const device PtVsaTri *t = &tris[triangle];
    PtVsaPoint at = pt_vsa_tri_corner(t, &states[t->state], corner);
    PtVsaCorner out;
    out.position = float4(at.x * 2 / float(target.width) - 1, 1 - at.y * 2 / float(target.rows), 0, 1);
    out.triangle = triangle;
    return out;
}

fragment PtVsaWords pt_vsa_pixel(PtVsaCorner in [[stage_in]], uint old_color [[color(0)]], uint old_aux [[color(1)]],
                                 const device PtVsaTri *tris [[buffer(0)]],
                                 const device PtVsaState *states [[buffer(1)]],
                                 device atomic_uint *add [[buffer(3)]],
                                 const device PtVsaTmuTable *tables [[buffer(4)]],
                                 const device uint8_t *ram [[buffer(5)]]) {
    const device PtVsaTri *t = &tris[in.triangle]; /* the records in place, not copied per pixel */
    PtVsaPixel p = pt_vsa_pipe_surface(t, &states[t->state], tables, ram, int(in.position.x), int(in.position.y),
                                       old_color, old_aux);
    // the master's rows, the slave's, or both chips' (twins); pixels in: each chip counts every row's. Summed over the
    // SIMD group first, one atomic add a group and counter: two or three adds to the same few words for every pixel
    // were most of a batch's GPU time.
    uint sli = states[t->state].sli, partner = pt_vsa_partner_row(sli, int(in.position.y));
    uint twin = (sli & PT_VSA_SLI_TWIN) != 0;
    // a helper lane (a pixel the GPU runs only for its neighbours) counts nothing - its own adds were dropped -
    // and the adds come from the first lane that is none
    uint real = simd_is_helper_thread() ? 0u : 1u;
    bool lead = real && simd_prefix_exclusive_sum(real) == 0;
    for (uint k = 0; k < 6; k++) {
        uint hit = real && (p.flags & (uint(PT_VSA_PX_CHROMA_FAIL) << k)) != 0;
        uint both = twin || (k == uint(PT_VSA_ADD_IN) && (sli & PT_VSA_SLI_SHARED));
        uint mine = simd_sum(hit && (!partner || both) ? 1u : 0u);
        uint theirs = simd_sum(hit && (partner || both) ? 1u : 0u);
        if (lead) {
            if (mine)
                atomic_fetch_add_explicit(&add[k], mine, memory_order_relaxed);
            if (theirs)
                atomic_fetch_add_explicit(&add[k + PT_VSA_ADD_PARTNER], theirs, memory_order_relaxed);
        }
    }
    uint step = real && (p.flags & PT_VSA_PX_ADVANCE) != 0;
    uint steps = simd_sum(step && (!partner || twin) ? 1u : 0u);
    uint partner_steps = simd_sum(step && (partner || twin) ? 1u : 0u);
    if (lead) {
        if (steps)
            atomic_fetch_add_explicit(&add[PT_VSA_ADD_STIPPLE], steps, memory_order_relaxed);
        if (partner_steps)
            atomic_fetch_add_explicit(&add[PT_VSA_ADD_PARTNER_STIPPLE], partner_steps, memory_order_relaxed);
    }
    PtVsaWords out; // a pixel the pipeline leaves alone gets its old words back
    out.color = p.color;
    out.aux = p.aux;
    return out;
}
