/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Firmware peer (station) management: tells the Wonder driver about AWDL
 * peers and their HT/VHT/HE capabilities so unicast frames reach them.
 */
#ifndef XOS_STATION_H
#define XOS_STATION_H

#include <stdbool.h>
#include <netinet/ether.h>
#include <stdint.h>

#include "state.h"
#include "wire.h"

void station_reset(int wlan_ifindex);
/* awdl_tlv_cb: collects capabilities and service records per peer. */
void station_tlv_cb(struct awdl_peer *peer, uint8_t type, const struct buf *val,
                    struct awdl_state *state, void *arg);
void station_peer_removed(const struct ether_addr *addr);
/* Sends DEL for every peer still known to the firmware. */
void station_clear(void);
/* A peer has been announced to the firmware for @delay_ms: the driver sets
 * peers up asynchronously and drops frames to a peer that is not set up yet. */
bool station_settled(long delay_ms);

/* Largest A-MSDU in bytes the peer accepts (from its HT/VHT capabilities). */
int station_max_amsdu(const struct ether_addr *addr);

#endif
