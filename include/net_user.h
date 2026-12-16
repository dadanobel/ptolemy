/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_NET_USER_H
#define PT_NET_USER_H
#include "net.h"
typedef struct PtUserNet PtUserNet;
/* Experimental rootless IPv4 NAT: ARP, DHCP, UDP, ICMP echo, guest-initiated TCP and forwarded inbound TCP (no IP
 * fragments or TCP window scaling). Explicit --network-user.
 * One CPU producer/consumer; worker sockets never touch guest memory. */
PtUserNet *pt_user_net_open(PtEvent *, _Atomic uint32_t *kick, uint8_t mac[6], int *error);
PtNetIo pt_user_net_io(PtUserNet *);
void pt_user_net_web(PtUserNet *, uint16_t port); /* new port-80 connections go to 127.0.0.1:port (0: off) */
/* Inbound TCP: connections to addr:hport (host order) reach the guest's gport, from the gateway 10.77.0.2.
 * 0, or an errno: ENOSPC when 8 forwards exist, EINVAL for a zero port, else the socket's error at bind or listen. */
int pt_user_net_forward(PtUserNet *, uint32_t addr, uint16_t hport, uint16_t gport);
void pt_user_net_close(PtUserNet *);
#endif
