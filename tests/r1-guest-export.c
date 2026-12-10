/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "pt_agent.h"
#include "pt_export.h"
#include "pt_sha256.h"
#include <sys/stat.h>
#include <sys/xattr.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <assert.h>
static volatile sig_atomic_t stopping;
static unsigned phase, called, commits, faults;
static uint64_t ms(void) {
    return 1;
}
static void input_tick(uint32_t t, uint64_t n) {
    (void)t;
    (void)n;
}
static uint8_t pt_export_bytes[PTA_CHUNK]; /* the guest's buffer: its address is 32 bits there, not here */
static PtExport *host; /* phases 6 and 7: the hypercalls reach the host's end, src/export.c */
static PtSha256 sent;
static int ptagent_call(uint32_t op, uint32_t token, uint32_t job, uint32_t b, uint32_t n, uint32_t reply[3]) {
    assert(token == 7 && job == 9);
    called++;
    if (host && op == PTA_EXPORT_BEGIN) {
        pt_sha256_init(&sent);
        return pt_export_begin(host, (uint64_t)b << 32 | n);
    }
    if (host && op == PTA_EXPORT_CHUNK) {
        uint64_t off = 0;
        for (unsigned i = 0; i < 8; i++)
            off = off << 8 | pt_export_bytes[i];
        pt_sha256_update(&sent, pt_export_bytes + 8, n - 8);
        int rc = pt_export_chunk(host, off, pt_export_bytes + 8, n - 8);
        pt_export_service(host);
        return rc;
    }
    if (host && op == PTA_EXPORT_COMMIT) {
        PtSha256 h = sent;
        uint8_t sha[32];
        pt_sha256_final(&h, sha);
        pt_export_service(host);
        return pt_export_commit(host, sha);
    }
    if (op == PTA_CHECK) {
        reply[0] = stopping;
        return PTA_OK;
    }
    if (op == PTA_EXPORT_BEGIN) {
        if (phase == 1)
            stopping = 1;
        return PTA_OK;
    }
    if (op == PTA_EXPORT_CHUNK) {
        if (phase == 2) {
            stopping = 1;
            return PTA_AGAIN;
        }
        if (phase == 5 && !faults) {
            faults = 1;
            return PTA_FAULT;
        }
        return PTA_OK;
    } /* 5: one page fault, then retried */
    assert(op == PTA_EXPORT_COMMIT);
    commits++;
    if (phase == 3) {
        stopping = 1;
        return PTA_AGAIN;
    }
    return PTA_OK;
}
#include "../guest/agent/export_builtin.h"
int main(void) {
    char path[] = "/private/tmp/pt-r1-worker.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && write(fd, "hello", 5) == 5);
    close(fd);
    char *argv[] = {"/Ptolemy/files", path, NULL};
    unsigned status;
    for (phase = 0; phase <= 5; phase++) {
        stopping = phase == 4;
        called = commits = 0;
        assert(pt_export_builtin(7, 9, argv, &status));
        if (!phase || phase == 5)
            assert(!status && commits == 1);
        else
            assert(status);
        if (phase == 1 || phase == 2 || phase == 4)
            assert(!commits);
        if (phase == 4)
            assert(!called);
        if (phase == 5)
            assert(faults == 1);
    }
    unlink(path);
    /* The whole way back: a file with 150000 bytes of data, 70000 of resources (their end inside the second chunk),
     * a type, a creator and the bundle bit, through the guest's reader and the host's writer. Phase 6: a host that
     * asks for forks gets the file as it is, less what belongs to its folder. Phase 7: asked as before, the data. */
    char dir[] = "/private/tmp/pt-r1-forks.XXXXXX", from[80], fork[112], to[80];
    static uint8_t data[150000], rsrc[70000], back[150001];
    uint8_t info[32] = "TEXTttxt\x21\x00\x00\x10\x00\x20\x00\x07", got[32];
    assert(mkdtemp(dir));
    for (unsigned i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i * 2654435761u >> 11);
    for (unsigned i = 0; i < sizeof rsrc; i++)
        rsrc[i] = (uint8_t)(i * 40503u >> 7);
    memset(info + 16, 0x5a, 16);
    snprintf(from, sizeof from, "%s/Read Me", dir);
    snprintf(fork, sizeof fork, "%s%s", from, _PATH_RSRCFORKSPEC);
    assert((fd = open(from, O_WRONLY | O_CREAT | O_EXCL, 0600)) >= 0 && write(fd, data, sizeof data) == sizeof data &&
           !close(fd));
    assert((fd = open(fork, O_WRONLY | O_CREAT, 0600)) >= 0 && write(fd, rsrc, sizeof rsrc) == sizeof rsrc && !close(fd));
    assert(!setxattr(from, XATTR_FINDERINFO_NAME, info, 32, 0, 0));
    info[8] = 0x20; /* as the Mac is to get it: not inited, no place, no reserved words, not put away */
    memset(info + 10, 0, 6);
    memset(info + 16, 0, 8);
    memset(info + 28, 0, 4);
    for (phase = 6; phase <= 7; phase++) {
        char *ask[] = {"/Ptolemy/files", from, phase == 6 ? "forks" : NULL, NULL};
        stopping = 0;
        assert((host = pt_export_open(dir, phase == 6 ? "forks" : "plain")));
        if (phase == 6)
            pt_export_forks(host);
        assert(pt_export_builtin(7, 9, ask, &status) && !status && pt_export_complete(host));
        pt_export_close(host);
        host = NULL;
        snprintf(to, sizeof to, "%s/%s", dir, phase == 6 ? "forks" : "plain");
        snprintf(fork, sizeof fork, "%s%s", to, _PATH_RSRCFORKSPEC);
        assert((fd = open(to, O_RDONLY)) >= 0 && read(fd, back, sizeof back) == sizeof data && !close(fd));
        assert(!memcmp(back, data, sizeof data) && "the data fork, to the byte");
        fd = open(fork, O_RDONLY);
        ssize_t n = fd < 0 ? 0 : read(fd, back, sizeof back);
        if (fd >= 0)
            close(fd);
        if (phase == 6) {
            assert(n == sizeof rsrc && !memcmp(back, rsrc, sizeof rsrc) && "the resource fork, to the byte");
            assert(getxattr(to, XATTR_FINDERINFO_NAME, got, 32, 0, 0) == 32 && !memcmp(got, info, 32));
        } else
            assert(!n && getxattr(to, XATTR_FINDERINFO_NAME, got, 32, 0, 0) < 0);
        unlink(to);
    }
    char *bad[] = {"/Ptolemy/files", from, "spoons", NULL};
    assert(pt_export_builtin(7, 9, bad, &status) && status == 2);
    unlink(from);
    assert(!rmdir(dir));
    puts("PASS: guest export success and Stop before BEGIN, after BEGIN, on backpressure and during COMMIT; one CHUNK "
         "fault retried; a file with its resource fork and Finder information from the guest's reader to the host's "
         "file");
}
