/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_WEB_EGRESS_H
#define PT_WEB_EGRESS_H
/* Antikythera's way out to the network: the proxy configuration WebKit and URLSession share (pt_web_egress), and
 * whether a page's host may be fetched at all (pt_web_destination_name: a public address or a DNS name). */
#import <Network/Network.h>
#include <stdbool.h>

nw_proxy_config_t pt_web_egress(void);
bool pt_web_destination_name(const char *host);
#endif
