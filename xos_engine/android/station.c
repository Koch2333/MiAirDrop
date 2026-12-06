// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Firmware peer (station) management for the Wonder driver.
 *
 * Behaviour matches the stock library: a peer is announced with
 * SET_STATION_INFO once it advertises capabilities (AWDL HT TLV or 802.11
 * elements in the container TLV) and either has an AID or has sent a service
 * response; it is updated when its capabilities change and deleted when the
 * peer goes away. At most seven peers are announced.
 */
#include "station.h"

#include <stdbool.h>
#include <string.h>
#include <time.h>

#include "log.h"
#include "peers.h"
#include "wonder_nl.h"

#define MAX_STATIONS 16
#define MAX_ACTIVE 7

#define TLV_SERVICE_RESPONSE 2
#define TLV_HT_CAPABILITIES 7
#define TLV_IEEE80211_CONTAINER 17

#define CAP_HT 1
#define CAP_VHT 2
#define CAP_HE 4
#define CAP_HE_6GHZ 8

#define IE_HT_CAP 45
#define IE_VHT_CAP 191
#define IE_EXT 255
#define IE_EXT_HE_CAP 35
#define IE_EXT_HE_6GHZ 59

struct station {
	bool used;
	bool active;     /* announced to the firmware */
	bool service;    /* peer sent a non-empty service response */
	uint32_t sent_cap;
	struct wnl_station info;
};

static struct station stations[MAX_STATIONS];
static int ifindex;
static struct timespec first_announced; /* zero until a peer is announced */

static struct station *lookup(const struct ether_addr *addr, bool create) {
	struct station *free_slot = NULL;
	for (int i = 0; i < MAX_STATIONS; i++) {
		if (stations[i].used && !memcmp(&stations[i].info.addr, addr, sizeof(*addr)))
			return &stations[i];
		if (!stations[i].used && !free_slot)
			free_slot = &stations[i];
	}
	if (!create || !free_slot)
		return NULL;
	memset(free_slot, 0, sizeof(*free_slot));
	free_slot->used = true;
	free_slot->info.addr = *addr;
	return free_slot;
}

static int active_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_STATIONS; i++)
		n += stations[i].used && stations[i].active;
	return n;
}

static void parse_ie(struct station *s, uint8_t tag, const uint8_t *data, int len) {
	struct wnl_station *info = &s->info;
	if (tag == IE_HT_CAP && len >= (int) sizeof(info->ht)) {
		memcpy(info->ht, data, sizeof(info->ht));
		info->cap |= CAP_HT;
	} else if (tag == IE_VHT_CAP && len >= (int) sizeof(info->vht)) {
		memcpy(info->vht, data, sizeof(info->vht));
		info->cap |= CAP_VHT;
	} else if (tag == IE_EXT && len >= 1 && data[0] == IE_EXT_HE_CAP && len >= 2) {
		int n = len - 1 > (int) sizeof(info->he) ? (int) sizeof(info->he) : len - 1;
		memset(info->he, 0, sizeof(info->he));
		memcpy(info->he, data + 1, n);
		info->he_len = n;
		info->cap |= CAP_HE;
	} else if (tag == IE_EXT && len >= 3 && data[0] == IE_EXT_HE_6GHZ) {
		memcpy(info->he6, data + 1, 2);
		info->cap |= CAP_HE_6GHZ;
	}
}

/* AWDL HT Capabilities TLV: 2 reserved bytes, HT capability info (le16),
 * A-MPDU parameters (u8), first two bytes of the RX MCS mask. */
static void parse_ht_tlv(struct station *s, const uint8_t *data, int len) {
	if (len < 7)
		return;
	memset(s->info.ht, 0, sizeof(s->info.ht));
	s->info.ht[0] = data[2]; /* capability info */
	s->info.ht[1] = data[3];
	s->info.ht[2] = data[4]; /* A-MPDU parameters */
	s->info.ht[3] = data[5]; /* MCS rx_mask[0..1] */
	s->info.ht[4] = data[6];
	s->info.cap |= CAP_HT;
}

static void maybe_announce(struct station *s, const char *why) {
	uint32_t action;
	if (!s->info.cap || (!s->info.aid && !s->service))
		return;
	if (s->active && s->sent_cap == s->info.cap)
		return;
	action = s->active ? WNL_STA_UPDATE : WNL_STA_NEW;
	if (action == WNL_STA_NEW && active_count() >= MAX_ACTIVE) {
		log_warn("SET_STATION_INFO suppress NEW for %s: active peers=%d limit=%d",
		         ether_ntoa(&s->info.addr), active_count(), MAX_ACTIVE);
		return;
	}
	if (wnl_set_station_info(ifindex, action, &s->info) < 0)
		return;
	s->active = true;
	s->sent_cap = s->info.cap;
	if (!first_announced.tv_sec && !first_announced.tv_nsec)
		clock_gettime(CLOCK_MONOTONIC, &first_announced);
	log_info("SET_STATION_INFO %s: action=%u peer=%s aid=%u cap=0x%x", why, action,
	         ether_ntoa(&s->info.addr), s->info.aid, s->info.cap);
}

bool station_settled(long delay_ms) {
	struct timespec now;
	if (!first_announced.tv_sec && !first_announced.tv_nsec)
		return false;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (now.tv_sec - first_announced.tv_sec) * 1000 +
	               (now.tv_nsec - first_announced.tv_nsec) / 1000000 >= delay_ms;
}

void station_reset(int wlan_ifindex) {
	memset(stations, 0, sizeof(stations));
	memset(&first_announced, 0, sizeof(first_announced));
	ifindex = wlan_ifindex;
}

void station_tlv_cb(struct awdl_peer *peer, uint8_t type, const struct buf *val,
                    struct awdl_state *state, void *arg) {
	(void) state;
	(void) arg;
	const uint8_t *data = buf_data(val);
	int len = buf_len(val);
	struct station *s;

	if (type != TLV_SERVICE_RESPONSE && type != TLV_HT_CAPABILITIES && type != TLV_IEEE80211_CONTAINER)
		return;
	s = lookup(&peer->addr, true);
	if (!s)
		return;
	switch (type) {
		case TLV_SERVICE_RESPONSE:
			if (len > 0)
				s->service = true;
			break;
		case TLV_HT_CAPABILITIES:
			parse_ht_tlv(s, data, len);
			break;
		case TLV_IEEE80211_CONTAINER:
			if (len >= 2 && data[1] + 2 <= len)
				parse_ie(s, data[0], data + 2, data[1]);
			break;
	}
	maybe_announce(s, "action_capability");
}

void station_peer_removed(const struct ether_addr *addr) {
	struct station *s = lookup(addr, false);
	if (!s)
		return;
	if (s->active && wnl_set_station_info(ifindex, WNL_STA_DEL, &s->info) == 0)
		log_info("SET_STATION_INFO removed peer=%s", ether_ntoa(addr));
	s->used = false;
}

void station_clear(void) {
	for (int i = 0; i < MAX_STATIONS; i++)
		if (stations[i].used)
			station_peer_removed(&stations[i].info.addr);
}

/* Largest A-MSDU a peer accepts, from its advertised capabilities: VHT
 * Max MPDU (3895, 7991, 11454 bytes, less MAC header and FCS) or else the HT
 * maximum A-MSDU (3839 or 7935); 3839 when nothing is known. */
int station_max_amsdu(const struct ether_addr *addr) {
	static const int vht_mpdu[] = {3895, 7991, 11454, 3895};
	struct station *s = lookup(addr, false);
	if (!s)
		return 3839;
	if (s->info.cap & CAP_VHT)
		return vht_mpdu[s->info.vht[0] & 3] - 34;
	if (s->info.cap & CAP_HT)
		return (s->info.ht[1] & 0x08) ? 7935 : 3839;
	return 3839;
}
