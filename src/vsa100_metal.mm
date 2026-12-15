/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Metal backend of the VSA-100 GPU path (pt_vsa100_gpu.h): linear textures over shared buffers, one for each
 * copy the batches keep (two of them a batch's colour and aux words), one render pipeline per word size, a batch as
 * one instanced draw that runs while the next ones are gathered: PT_VSA_SETS sets of records, a batch waits for the
 * one that many back (b6-c364; four, the batches the model keeps texels for: with two the FIFO thread waited for the
 * GPU over a third of its time). The card's memory is a buffer of the shader as it lies, without a copy: the texture
 * units read their texels from it. Everything a pixel does is in pt_vsa100_pipe.h, compiled into the shader
 * (vsa100_metal.metal). */
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
extern "C" {
#include "pt_vsa100_gpu.h"
}

/* pt_vsa100_pipe.h and vsa100_metal.metal as one string (tools/build-optics.sh). */
static const char kSource[] =
#include "vsa100_metal_source.inc"
        ;

enum { PT_VSA_SETS = PT_VSA_DEPTH };

@interface PtVsaMetal : NSObject {
  @public
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLRenderPipelineState> pipeline[2]; /* 16-bit words, 32-bit words */
    id<MTLBuffer> memory[PT_VSA_SLOTS], ram;
    id<MTLBuffer> tris[PT_VSA_SETS], states[PT_VSA_SETS], add[PT_VSA_SETS], tables[PT_VSA_SETS]; /* per batch */
    id<MTLCommandBuffer> flight[PT_VSA_SETS];
    unsigned next; /* the set of the next batch, the oldest in flight */
    int failed; /* a batch since the last wait */
    int drop[PT_VSA_SETS]; /* the batch's counters are dropped (a clear after it was submitted), its stipple steps kept */
    uint32_t done[PT_VSA_ADDS]; /* the counters of the batches waited for since */
    id<MTLTexture> texture[PT_VSA_SLOTS];
    unsigned made; /* of them */
    unsigned width, rows, bytes;
    const uint8_t *card; /* the memory `ram` was made of */
}
@end
@implementation PtVsaMetal
@end

/* n target textures for a buffer of width x rows at 2 or 4 bytes a pixel, made anew when the size changes. */
static int slots(void *ctx, unsigned width, unsigned rows, unsigned bytes, unsigned n, void **out) {
    PtVsaMetal *m = (__bridge PtVsaMetal *)ctx;
    if (n > PT_VSA_SLOTS)
        return 0;
    if (m->width != width || m->bytes != bytes || m->rows < rows || m->made < n) {
        MTLPixelFormat format = bytes == 4 ? MTLPixelFormatR32Uint : MTLPixelFormatR16Uint;
        NSUInteger pitch = (NSUInteger)width * bytes;
        m->width = m->rows = m->bytes = m->made = 0;
        if (!width || !rows || pitch % [m->device minimumLinearTextureAlignmentForPixelFormat:format])
            return 0;
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                     width:width
                                                                                    height:rows
                                                                                 mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModeShared;
        for (unsigned i = 0; i < n; i++) {
            m->memory[i] = [m->device newBufferWithLength:pitch * rows options:MTLResourceStorageModeShared];
            m->texture[i] = [m->memory[i] newTextureWithDescriptor:d offset:0 bytesPerRow:pitch];
            if (!m->texture[i])
                return 0;
        }
        m->width = width;
        m->rows = rows;
        m->bytes = bytes;
        m->made = n;
    }
    for (unsigned i = 0; i < n; i++)
        out[i] = m->memory[i].contents;
    return 1;
}
static int surfaces(void *ctx, unsigned width, unsigned rows, unsigned bytes, void **color, void **aux) {
    void *out[2];
    if (!slots(ctx, width, rows, bytes, 2, out))
        return 0;
    *color = out[0];
    *aux = out[1];
    return 1;
}
/* The texture over a memory slots gave; -1: none. */
static int slot_at(PtVsaMetal *m, const void *memory) {
    for (unsigned i = 0; i < m->made; i++)
        if (m->memory[i].contents == memory)
            return (int)i;
    return -1;
}
/* The batch of set k done: its counters into done. */
static void harvest(PtVsaMetal *m, unsigned k) {
    id<MTLCommandBuffer> commands = m->flight[k];
    if (!commands)
        return;
    [commands waitUntilCompleted];
    if (commands.status != MTLCommandBufferStatusCompleted) {
        static unsigned shown;
        if (shown++ < 4)
            fprintf(stderr, "voodoo5 gpu: draw failed: %s\n", commands.error.localizedDescription.UTF8String);
        m->failed = 1;
    } else {
        const uint32_t *add = (const uint32_t *)m->add[k].contents;
        for (unsigned i = m->drop[k] ? PT_VSA_ADD_STIPPLE : 0; i < PT_VSA_ADDS; i++)
            m->done[i] += add[i];
    }
    m->flight[k] = nil;
    m->drop[k] = 0;
}
/* One batch as one instanced draw into the targets; the command buffer is committed without a wait. */
static int submit(void *ctx, PtVsaBatch *b) {
    @autoreleasepool {
        PtVsaMetal *m = (__bridge PtVsaMetal *)ctx;
        struct {
            uint32_t width, rows;
        } target = {m->width, m->rows};
        if (m->card != b->ram) { /* whole pages only: the engine maps the card's memory so */
            m->card = b->ram;
            m->ram = (uintptr_t)b->ram % (uintptr_t)getpagesize()
                             ? nil
                             : [m->device newBufferWithBytesNoCopy:(void *)b->ram
                                                            length:PT_VSA_MEM_BYTES
                                                           options:MTLResourceStorageModeShared
                                                       deallocator:nil];
            if (!m->ram)
                fputs("voodoo5 gpu: the card's memory is not a Metal buffer: textures are drawn on the CPU\n", stderr);
        }
        unsigned textured = 0;
        for (unsigned i = 0; i < b->states; i++)
            textured |= b->state[i].path >> 27 & 1;
        if (textured && !m->ram)
            return 0;
        int at[2] = {slot_at(m, b->color), slot_at(m, b->aux)};
        if (at[0] < 0 || at[1] < 0 || at[0] == at[1])
            return 0;
        unsigned k = m->next;
        harvest(m, k); /* its records are this batch's */
        m->next = (k + 1) % PT_VSA_SETS;
        memcpy(m->tris[k].contents, b->tri, b->tris * sizeof *b->tri);
        memcpy(m->states[k].contents, b->state, b->states * sizeof *b->state);
        memcpy(m->tables[k].contents, b->table, b->tables * sizeof *b->table);
        memset(m->add[k].contents, 0, sizeof b->add);
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        for (unsigned i = 0; i < 2; i++) {
            pass.colorAttachments[i].texture = m->texture[at[i]];
            pass.colorAttachments[i].loadAction = MTLLoadActionLoad;
            pass.colorAttachments[i].storeAction = MTLStoreActionStore;
        }
        id<MTLCommandBuffer> commands = [m->queue commandBuffer];
        id<MTLRenderCommandEncoder> e = [commands renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:m->pipeline[b->bytes == 4]];
        [e setVertexBuffer:m->tris[k] offset:0 atIndex:0];
        [e setVertexBuffer:m->states[k] offset:0 atIndex:1];
        [e setVertexBytes:&target length:sizeof target atIndex:2];
        [e setFragmentBuffer:m->tris[k] offset:0 atIndex:0];
        [e setFragmentBuffer:m->states[k] offset:0 atIndex:1];
        [e setFragmentBuffer:m->add[k] offset:0 atIndex:3];
        [e setFragmentBuffer:m->tables[k] offset:0 atIndex:4];
        /* a batch without textures reads neither */
        [e setFragmentBuffer:m->ram ? m->ram : m->tables[k] offset:0 atIndex:5];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3 instanceCount:b->tris];
        [e endEncoding];
        [commands commit];
        m->flight[k] = commands;
        return 1;
    }
}
/* nopCMD's clear: the counters of the batches in flight and of those harvested since the last finish dropped. */
static void drop_counts(void *ctx) {
    PtVsaMetal *m = (__bridge PtVsaMetal *)ctx;
    for (unsigned k = 0; k < PT_VSA_SETS; k++)
        if (m->flight[k])
            m->drop[k] = 1;
    memset(m->done, 0, PT_VSA_ADD_STIPPLE * sizeof m->done[0]);
}
/* Waits until no more than `keep` of the newest batches are in flight; the counters wait for finish. */
static void wait_upto(void *ctx, unsigned keep) {
    PtVsaMetal *m = (__bridge PtVsaMetal *)ctx;
    for (unsigned j = 0; j + keep < PT_VSA_SETS; j++) /* the oldest first */
        harvest(m, (m->next + j) % PT_VSA_SETS);
}
/* Whether no more than `keep` of the newest batches are still drawing: their command buffers' status, no wait. */
static int drawn_upto(void *ctx, unsigned keep) {
    PtVsaMetal *m = (__bridge PtVsaMetal *)ctx;
    for (unsigned j = 0; j + keep < PT_VSA_SETS; j++) { /* the oldest first */
        id<MTLCommandBuffer> commands = m->flight[(m->next + j) % PT_VSA_SETS];
        if (commands && commands.status < MTLCommandBufferStatusCompleted)
            return 0;
    }
    return 1;
}
/* The batches in flight but the newest `keep` drawn, waited for without the card's lock: their command buffers held under it, then let go
 * of it while they finish. harvest takes them up later at once. */
static void settle_unlocked(void *ctx, unsigned keep, void (*unlock)(void *), void (*lock)(void *), void *arg) {
    PtVsaMetal *m = (__bridge PtVsaMetal *)ctx;
    id<MTLCommandBuffer> held[PT_VSA_SETS];
    unsigned n = 0;
    for (unsigned j = 0; j + keep < PT_VSA_SETS; j++) /* the oldest first */
        if (m->flight[(m->next + j) % PT_VSA_SETS])
            held[n++] = m->flight[(m->next + j) % PT_VSA_SETS];
    if (!n)
        return;
    unlock(arg);
    for (unsigned i = 0; i < n; i++)
        [held[i] waitUntilCompleted];
    lock(arg);
}
/* Waits for the batches in flight and adds their counters (PT_VSA_ADD_*: pixels that failed the chroma, depth, alpha
 * and stencil tests, and the like) to add[]. */
static int finish(void *ctx, uint32_t add[PT_VSA_ADDS]) {
    PtVsaMetal *m = (__bridge PtVsaMetal *)ctx;
    for (unsigned j = 0; j < PT_VSA_SETS; j++) /* the oldest first */
        harvest(m, (m->next + j) % PT_VSA_SETS);
    for (unsigned i = 0; i < PT_VSA_ADDS; i++)
        add[i] += m->done[i];
    memset(m->done, 0, sizeof m->done);
    int ok = !m->failed;
    m->failed = 0;
    return ok;
}
int pt_vsa100_metal(PtVsaGpuBackend *out) {
    @autoreleasepool {
        static id<MTLDevice> device; /* the system's device, as Optics and the window use */
        static id<MTLRenderPipelineState> built[2]; /* the shader is built once, for both cards */
        PtVsaMetal *m = [PtVsaMetal new];
        NSError *error = nil;
        if (!device)
            device = MTLCreateSystemDefaultDevice();
        m->device = device;
        /* The fragment function reads the words it replaces from the attachments ([[color(n)]] inputs, programmable
         * blending): Apple-family GPUs only. On an Intel Mac's Radeon Pro 555X every pixel was lost, on its UHD 630
         * depth and pixel counts differed: the CPU draws there. */
        if (!device || ![device supportsFamily:MTLGPUFamilyApple1]) {
            fprintf(stderr, "voodoo5 gpu: %s is not an Apple GPU (no programmable blending): the CPU draws\n",
                    device ? device.name.UTF8String : "no Metal device");
            return 0;
        }
        if (!built[0] || !built[1]) {
            MTLCompileOptions *options = [MTLCompileOptions new];
            options.mathMode = MTLMathModeSafe;
            id<MTLLibrary> library = [device newLibraryWithSource:@(kSource) options:options error:&error];
            for (unsigned i = 0; i < 2 && library; i++) {
                MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
                d.vertexFunction = [library newFunctionWithName:@"pt_vsa_corner"];
                d.fragmentFunction = [library newFunctionWithName:@"pt_vsa_pixel"];
                d.colorAttachments[0].pixelFormat = d.colorAttachments[1].pixelFormat =
                        i ? MTLPixelFormatR32Uint : MTLPixelFormatR16Uint;
                built[i] = [device newRenderPipelineStateWithDescriptor:d error:&error];
            }
        }
        m->pipeline[0] = built[0];
        m->pipeline[1] = built[1];
        m->queue = [m->device newCommandQueue];
        int made = 1;
        for (unsigned k = 0; k < PT_VSA_SETS; k++) {
            m->tris[k] = [m->device newBufferWithLength:PT_VSA_BATCH_TRIS * sizeof(PtVsaTri)
                                                options:MTLResourceStorageModeShared];
            m->states[k] = [m->device newBufferWithLength:PT_VSA_BATCH_STATES * sizeof(PtVsaState)
                                                  options:MTLResourceStorageModeShared];
            m->add[k] = [m->device newBufferWithLength:PT_VSA_ADDS * sizeof(uint32_t)
                                               options:MTLResourceStorageModeShared];
            m->tables[k] = [m->device newBufferWithLength:PT_VSA_BATCH_TABLES * sizeof(PtVsaTmuTable)
                                                  options:MTLResourceStorageModeShared];
            made &= m->tris[k] && m->states[k] && m->add[k] && m->tables[k];
        }
        if (!m->pipeline[0] || !m->pipeline[1] || !m->queue || !made) {
            fprintf(stderr, "voodoo5 gpu: no Metal pipeline: %s\n",
                    error ? error.localizedDescription.UTF8String : "no device");
            return 0;
        }
        out->ctx = (__bridge_retained void *)m; /* lives as long as the card */
        out->surfaces = surfaces;
        out->slots = slots;
        out->draw = NULL;
        out->submit = submit;
        out->wait = finish;
        out->wait_upto = wait_upto;
        out->drop_counts = drop_counts;
        out->settle_unlocked = settle_unlocked;
        out->drawn_upto = drawn_upto;
        out->depth = PT_VSA_SETS; /* a batch waits for the one PT_VSA_SETS back */
        return 1;
    }
}
