/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Inbound forwarding (--forward): the test is both the host client and the guest. The host connects to the
 * forward's listener; the "guest" answers the gateway's SYN through transmit()/receive() and a real worker thread. */
#include "../src/net_user.c"
#include <assert.h>
#include <signal.h>
enum { GPORT = 22, BULK = 300000 };
static PtNetIo io;
static const uint8_t guest_mac[6] = {2, 0x50, 0x54, 0, 0, 15};
typedef struct {
    uint16_t sport, dport;
    uint32_t seq, ack;
    unsigned flags, wnd, len, mss;
    uint8_t data[1500];
} Seg;
static uint8_t pattern(unsigned i) {
    return (uint8_t)(i * 7 ^ i >> 9);
}
static uint32_t pseudo(unsigned n) {
    return (GUEST >> 16) + (GUEST & 65535) + (GATEWAY >> 16) + (GATEWAY & 65535) + 6 + n;
}
/* One guest segment to the gateway; a SYN carries MSS mss. */
static void out(uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack, unsigned flags, unsigned wnd, const void *d,
                unsigned n, unsigned mss) {
    uint8_t f[1514] = {0};
    memcpy(f + 6, guest_mac, 6);
    w16(f + 12, 0x800);
    uint8_t *ip = f + 14, *t = ip + 20;
    unsigned head = flags & TSYN ? 24 : 20;
    ip[0] = 0x45;
    w16(ip + 2, 20 + head + n);
    ip[8] = 64;
    ip[9] = 6;
    w32(ip + 12, GUEST);
    w32(ip + 16, GATEWAY);
    w16(ip + 10, sum(ip, 20, 0));
    w16(t, sport);
    w16(t + 2, dport);
    w32(t + 4, seq);
    w32(t + 8, ack);
    t[12] = head * 4;
    t[13] = flags;
    w16(t + 14, wnd);
    if (flags & TSYN)
        w32(t + 20, 0x02040000 | mss);
    if (n)
        memcpy(t + head, d, n);
    w16(t + 16, sum(t, head + n, pseudo(head + n)));
    while (io.send(io.opaque, f, 34 + head + n) == EAGAIN)
        usleep(100);
}
/* Next frame for the guest: a well-formed TCP segment from the gateway with valid checksums. */
static int in(Seg *s, unsigned timeout) {
    uint8_t f[PT_NET_FRAME];
    int n;
    uint64_t end = ms() + timeout;
    while ((n = io.receive(io.opaque, f, sizeof f)) <= 0) {
        if (ms() > end)
            return 0;
        usleep(100);
    }
    const uint8_t *ip = f + 14, *t = ip + 20;
    unsigned total = u16(ip + 2), head = (t[12] >> 4) * 4;
    assert(n >= 54 && !memcmp(f, guest_mac, 6) && !memcmp(f + 6, router, 6) && u16(f + 12) == 0x800 && ip[0] == 0x45 &&
           ip[9] == 6 && !sum(ip, 20, 0) && u32(ip + 12) == GATEWAY && u32(ip + 16) == GUEST);
    assert(total + 14 == (unsigned)n && head >= 20 && total >= 20 + head && !sum(t, total - 20, pseudo(total - 20)));
    *s = (Seg){u16(t), u16(t + 2),  u32(t + 4),        u32(t + 8),
               t[13],  u16(t + 14), total - 20 - head, head == 24 && t[20] == 2 && t[21] == 4 ? u16(t + 22) : 0,
               {0}};
    memcpy(s->data, t + head, s->len);
    return 1;
}
static uint8_t bulk[BULK];
static int sender;
static void *send_bulk(void *unused) {
    (void)unused;
    for (unsigned off = 0; off < BULK;) {
        ssize_t w = send(sender, bulk + off, BULK - off, 0);
        assert(w > 0);
        off += w;
    }
    return NULL;
}
static int quiet(unsigned timeout) {
    Seg s;
    return !in(&s, timeout);
}
static int client(uint16_t port, uint32_t addr) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr = {htonl(addr)}};
    assert(fd >= 0);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa)) {
        close(fd);
        return -1;
    }
    return fd;
}
static uint16_t free_port(void) {
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_addr = {htonl(0x7f000001)}};
    socklen_t l = sizeof sa;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(!bind(fd, (struct sockaddr *)&sa, sizeof sa) && !getsockname(fd, (struct sockaddr *)&sa, &l));
    close(fd);
    return ntohs(sa.sin_port);
}
/* The guest's side of an inbound open: the gateway's SYN (lose of them dropped, so the timer resends), our SYN-ACK
 * with the given MSS and window, the gateway's ACK. Returns the gateway's next sequence; *peer gets its port. */
static uint32_t accept_guest(uint32_t iss, unsigned wnd, unsigned mss, unsigned lose, uint16_t *peer) {
    Seg s;
    for (unsigned i = 0; i <= lose; i++)
        assert(in(&s, 2000) && s.flags == TSYN && s.dport == GPORT && s.mss == 1460 && s.len == 0 &&
               s.sport >= 49152);
    *peer = s.sport;
    out(GPORT, s.sport, iss, s.seq + 1, TSYN | TACK, wnd, NULL, 0, mss);
    uint32_t next = s.seq + 1;
    assert(in(&s, 2000) && s.flags == TACK && s.seq == next && s.ack == iss + 1);
    return next;
}
int main(void) {
    signal(SIGPIPE, SIG_IGN);
    uint8_t mac[6];
    int error;
    PtUserNet *h = pt_user_net_open(NULL, NULL, mac, &error);
    assert(h && !error && !memcmp(mac, guest_mac, 6));
    io = pt_user_net_io(h);
    Seg s;
    uint16_t hport = free_port(), peer;
    /* Forward off: a guest segment to the gateway's TCP is dropped exactly as before (no reply), and the host port
     * is not listening. */
    out(40000, 22, 1, 0, TSYN, 65535, NULL, 0, 1460);
    assert(quiet(700));
    assert(client(hport, 0x7f000001) < 0);
    /* Bad arguments and the bind error come back at the call. */
    assert(pt_user_net_forward(h, 0x7f000001, 0, GPORT) == EINVAL);
    assert(pt_user_net_forward(h, 0x7f000001, hport, GPORT) == 0);
    assert(pt_user_net_forward(h, 0x7f000001, hport, GPORT) == EADDRINUSE);
    /* Forward on: an unsolicited guest SYN to the gateway is refused with RST, never dialled out. */
    out(40001, 22, 1000, 0, TSYN, 65535, NULL, 0, 1460);
    assert(in(&s, 2000) && s.flags == (TRST | TACK) && s.ack == 1001);
    /* 1. Open with one lost SYN, data both ways (host to guest in bulk, windowed), guest FIN first, host FIN. */
    int fd = client(hport, 0x7f000001);
    assert(fd >= 0);
    uint32_t gseq = 7000, rcv = accept_guest(gseq, 8192, 1200, 1, &peer);
    gseq++;
    static uint8_t got[BULK];
    for (unsigned i = 0; i < BULK; i++)
        bulk[i] = pattern(i);
    pthread_t th;
    sender = fd;
    assert(!pthread_create(&th, NULL, send_bulk, NULL));
    /* The guest drains: only in-order bytes are kept, every segment fits its 8192 window and its 1200 MSS. */
    for (uint32_t start = rcv; rcv - start < BULK;) {
        assert(in(&s, 5000));
        if (!s.len)
            continue;
        assert(s.sport == peer && s.dport == GPORT && s.len <= 1200 && (int32_t)(s.seq + s.len - rcv - 8192) <= 0);
        if (s.seq == rcv) {
            memcpy(got + (rcv - start), s.data, s.len);
            rcv += s.len;
        }
        out(GPORT, peer, gseq, rcv, TACK, 8192, NULL, 0, 0);
    }
    pthread_join(th, NULL);
    assert(!memcmp(got, bulk, BULK));
    out(GPORT, peer, gseq, rcv, TACK | TPSH, 8192, "SSH-2.0-guest\r\n", 15, 0);
    gseq += 15;
    char line[32] = {0};
    for (unsigned n = 0; n < 15;) {
        ssize_t r = recv(fd, line + n, 15 - n, 0);
        assert(r > 0);
        n += r;
    }
    assert(!strcmp(line, "SSH-2.0-guest\r\n"));
    do
        assert(in(&s, 2000));
    while (s.ack != gseq);
    out(GPORT, peer, gseq, rcv, TACK | TFIN, 8192, NULL, 0, 0);
    gseq++;
    assert(recv(fd, line, 1, 0) == 0); /* the guest's FIN reaches the host as EOF */
    close(fd);
    do
        assert(in(&s, 2000));
    while (!(s.flags & TFIN));
    assert(s.seq == rcv && s.ack == gseq);
    out(GPORT, peer, gseq, rcv + 1, TACK, 8192, NULL, 0, 0);
    usleep(200000);
    for (unsigned i = 0; i < TCPS; i++)
        assert(!h->tcp[i].state);
    /* 2. Host closes first: its FIN reaches the guest, the guest's FIN closes the slot. */
    fd = client(hport, 0x7f000001);
    gseq = 9000;
    rcv = accept_guest(gseq, 65535, 1460, 0, &peer);
    gseq++;
    shutdown(fd, SHUT_WR);
    do
        assert(in(&s, 2000));
    while (!(s.flags & TFIN));
    assert(s.seq == rcv);
    out(GPORT, peer, gseq, rcv + 1, TACK | TFIN, 65535, NULL, 0, 0);
    gseq++;
    assert(recv(fd, line, 1, 0) == 0);
    close(fd);
    usleep(200000);
    for (unsigned i = 0; i < TCPS; i++)
        assert(!h->tcp[i].state);
    /* 3. Guest port closed: the guest answers the SYN with RST and the host sees the connection end, not a hang. */
    fd = client(hport, 0x7f000001);
    do /* skip case 2's last ACK */
        assert(in(&s, 2000));
    while (s.flags != TSYN);
    out(GPORT, s.sport, 0, s.seq + 1, TRST | TACK, 0, NULL, 0, 0);
    struct timeval tv = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ssize_t r = recv(fd, line, 1, 0);
    assert(r == 0 || (r < 0 && errno == ECONNRESET));
    close(fd);
    /* 4. The guest never answers: the gateway gives up after its SYN timeout and the host connection ends. */
    fd = client(hport, 0x7f000001);
    tv.tv_sec = 40;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    uint64_t t0 = ms();
    r = recv(fd, line, 1, 0);
    assert((r == 0 || (r < 0 && errno == ECONNRESET)) && ms() - t0 < 35000);
    close(fd);
    while (in(&s, 100)) {
    }
    /* Close: the listener goes with the backend. */
    pt_user_net_close(h);
    assert(client(hport, 0x7f000001) < 0);
    puts("r1-forward: ok");
    return 0;
}
