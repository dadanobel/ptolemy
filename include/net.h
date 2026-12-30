/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_NET_H
#define PT_NET_H
#include "dma.h"
enum {
    PT_NET_FRAME = 2048,
    PT_NET_QUEUE = 64
};
/* send copies the packet; receive returns a complete frame or zero. CPU owner.
 * EAGAIN is backpressure, never a successful transmit. */
typedef struct {
    void *opaque;
    int (*send)(void *, const uint8_t *, unsigned);
    int (*receive)(void *, uint8_t *, unsigned);
    int (*link)(void *);
} PtNetIo;
typedef struct {
    PtRam ram;
    PtNetIo io;
    uint8_t reg[256], mac[6], pending[4];
    uint32_t producer;
    int bus_master, link_up;
    void (*irq)(void *, int);
    void *opaque;
    uint64_t tx, rx, dropped, faults;
    uint64_t (*clock)(void), tctr_ns, timer_due;
    int timer_wait; /* TCTR/TimerInt: clock in ns (NULL: the timer never fires) */
    uint16_t ee_cmd, ee_word; /* the 93C46 EEPROM behind Cfg9346 */
    uint8_t ee_bits, ee_state, ee_addr, ee_out, ee_sk, ee_do;
} PtNetRtl;
void pt_net_rtl_init(PtNetRtl *, PtRam, const uint8_t mac[6], PtNetIo, void (*)(void *, int), void *);
void pt_net_rtl_pci(uint8_t config[256], uint8_t mask[256]);
int pt_net_rtl_access(PtNetRtl *, unsigned offset, uint8_t *, unsigned, int write);
void pt_net_rtl_service(PtNetRtl *);
uint64_t pt_net_rtl_deadline(const PtNetRtl *); /* the TimerInt interrupt's time, UINT64_MAX when none */
enum { PT_GEM_BAR_SIZE = 0x200000 };
typedef struct {
    PtRam ram;
    PtNetIo io;
    void (*irq)(void *, int);
    void *opaque;
    uint32_t reg[0x9060 / 4], status, mdio_shift, mdio_reply;
    uint16_t phy[32];
    uint8_t rx_frame[PT_NET_FRAME];
    unsigned rx_pending;
    uint8_t mac[6], mdio_bits, mdio_read_bits, mdio_pin, mdio_active;
    int bus_master, link_up;
    uint64_t tx, rx, dropped, faults;
    uint64_t reads, writes, refused, phy_reads; /* development: did a guest driver talk to the card at all */
} PtNetGem;
/* The UniNorth 2 GEM Ethernet (net_gem.c): reset with the MAC address in the station registers; frames go through io,
 * the interrupt line through irq(opaque, level). */
void pt_net_gem_init(PtNetGem *, PtRam, const uint8_t mac[6], PtNetIo, void (*)(void *, int), void *);
/* Its PCI configuration (Apple 106b:0032, network class, INTA) and the bits the guest may write. */
void pt_net_gem_pci(uint8_t config[256], uint8_t mask[256]);
/* A CPU access to its BAR; byte and halfword accesses merge into whole registers. */
int pt_net_gem_access(PtNetGem *, unsigned offset, uint8_t *, unsigned, int write);
/* Link and MIF polling, then frames both ways while DMA is on and the link is up. */
void pt_net_gem_service(PtNetGem *);
/* No timer of its own: the backend and the CPU owner's service loop wake it. */
uint64_t pt_net_gem_deadline(const PtNetGem *);

typedef struct PtNetHost PtNetHost;
/* Control thread opens/closes; worker never touches guest RAM. status is a
 * vmnet status for direct mode, or errno for the local helper connection. */
PtNetHost *pt_net_host_open(PtEvent *, _Atomic uint32_t *kick, uint8_t mac[6], int *status);
PtNetHost *pt_net_host_open_bridged(const char *bridge, const char *uuid, PtEvent *, _Atomic uint32_t *kick,
                                    uint8_t mac[6], int *status);
PtNetHost *pt_net_host_socket(const char *path, PtEvent *, _Atomic uint32_t *kick, uint8_t mac[6], int *status);
PtNetIo pt_net_host_io(PtNetHost *);
/* Optional helper wakeup; callback runs on the backend queue, never touches guest RAM. */
void pt_net_host_notify(PtNetHost *, void (*)(void *), void *);
int pt_net_host_close(PtNetHost *);
#endif
