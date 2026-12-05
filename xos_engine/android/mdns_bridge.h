/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * AWDL service discovery to mDNS bridge.
 *
 * Apple devices that only receive AirDrop announce their _airdrop._tcp
 * records in the AWDL Service Response TLV instead of answering multicast
 * DNS. The bridge caches those records per peer and replays them on the host
 * interface as mDNS responses from the peer, so ordinary mDNS browsers on the
 * phone find the device.
 */
#ifndef XOS_MDNS_BRIDGE_H
#define XOS_MDNS_BRIDGE_H

#include <netinet/ether.h>
#include <stdint.h>

#include "io.h"
#include "state.h"
#include "wire.h"

void bridge_reset(void);
/* Service Response TLV (type 2) from @peer. */
void bridge_service_response(struct awdl_peer *peer, const struct buf *val);
/* Any TLV of an action frame from @addr: replay its records after the frame. */
void bridge_frame_from(const struct ether_addr *addr);
/* After each received frame: replays pending peers' records on the host. */
void bridge_flush(const struct io_state *io);
void bridge_peer_removed(const struct ether_addr *addr);
/* Outgoing multicast frame from the host: learns our own AirDrop records. */
void bridge_host_packet(const uint8_t *frame, int len);
/* Appends our records as Service Response TLVs; returns bytes written. */
int bridge_append_tlvs(uint8_t *out, int room);

#endif
