// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * AWDL channel schedule in the WLAN firmware (Wonder channel hopping).
 *
 * When the Wi-Fi STA is connected on another 5/6 GHz channel, the firmware has
 * to share one radio between it and the AWDL channel. Left to itself it
 * switches on its own timetable, which peers cannot know, so their frames and
 * ours get lost. Instead the firmware follows our AWDL channel sequence: AWDL
 * in slots 0-2 and 8-10 of each 16-slot period (macOS uses the same idle
 * pattern) plus, for each known peer, slots it listens in if fewer than one
 * per half period would be shared (an idle Mac on its own 5 GHz network may
 * be on the AWDL channel in two slots only); the STA's channel in the others.
 * AWDL gets every slot while data is flowing (as Apple devices do during
 * transfers), until a peer is heard, and for half a period every 6 s, when a
 * peer not synchronised with us could otherwise be missed. Our advertised
 * channel sequence says exactly that, so peers only send when we listen.
 *
 * The Wi-Fi channel is checked every second: if the STA stops conflicting
 * while AWDL runs, AWDL gets every slot; hopping itself can only be turned on
 * when AWDL starts (the driver applies it in wonder_start).
 *
 * The schedule is started on an AWDL slot boundary: GET_MAC_TSF pairs the
 * firmware TSF with CLOCK_MONOTONIC, the clock AWDL timing uses. It is sent
 * again every second and whenever the pattern changes.
 */
#include "hopping.h"

#include <net/if.h>
#include <stdlib.h>
#include <sys/system_properties.h>
#include <string.h>

#include "channel.h"
#include "ieee80211.h"
#include "log.h"
#include "peers.h"
#include "sync.h"
#include "wonder_nl.h"
#include "wonder_ven_cmd.h"

#define WIFI_IFNAME "wlan0"
#define SLOTS AWDL_CHANSEQ_LENGTH
#define EAW_TU 64
#define RESEND_US 1000000
#define BUSY_US 1500000
#define MIN_LEAD_US 15000
/* The AWDL channel's 80 MHz block (channels 149-161). */
#define AWDL_BLOCK_LOW 5735
#define AWDL_BLOCK_HIGH 5815
/* Our idle AWDL slots: 0-2 and 8-10, as macOS uses when idle. */
#define BASE_MASK 0x0707
#define PEER_FRESH_US 3000000
/* Until a peer is heard, and for one period every DISCOVER_US after, AWDL
 * gets every slot: a peer not synchronised with us (another cluster) may
 * listen in none of our slots. */
#define DISCOVER_US 6000000

static struct {
	bool enabled;
	uint16_t mask;      /* our slots on the AWDL channel */
	uint64_t last_discover;
	const char *why;
	int wlan_ifindex;   /* raw AWDL interface */
	int wifi_ifindex;
	uint32_t awdl_freq;
	uint32_t sta_freq;
	uint64_t last_send;
	uint64_t busy_until;
	uint64_t last_traffic;
	uint64_t last_log;
	uint64_t last_check;
	int flips;          /* consecutive checks that disagree with conflict */
	bool conflict;      /* the STA needs the radio on another channel */
	bool active;        /* AWDL is running (hopping_wanted was called) */
} hop;

bool hopping_log;
int hopping_test; /* research: 1 always all slots, 2 never hop */

static bool conflicts(uint32_t sta_freq) {
	/* 2.4 GHz runs on the other MAC (DBS); the AWDL block itself is shared. */
	return sta_freq >= 4900 && (sta_freq < AWDL_BLOCK_LOW || sta_freq > AWDL_BLOCK_HIGH);
}

bool hopping_wanted(int wlan_ifindex, uint32_t awdl_freq) {
	memset(&hop, 0, sizeof(hop));
	hop.wlan_ifindex = wlan_ifindex;
	hop.awdl_freq = awdl_freq;
	hop.wifi_ifindex = if_nametoindex(WIFI_IFNAME);
	hop.active = awdl_freq >= 5000;
	if (awdl_freq < 5000 || !hop.wifi_ifindex)
		return false;
	hop.sta_freq = wnl_get_iface_freq(hop.wifi_ifindex);
	hop.conflict = conflicts(hop.sta_freq) && hopping_test != 2;
	return hop.conflict;
}

void hopping_enable(void) {
	hop.enabled = true;
	log_info("channel hopping: AWDL %u MHz shares the radio with Wi-Fi %u MHz", hop.awdl_freq, hop.sta_freq);
}

/* Slots (ours) in which a known peer listens on the AWDL channel. */
static uint16_t peer_slots(struct awdl_state *state, uint64_t now, int *valid) {
	uint64_t eaw_us = ieee80211_tu_to_usec(EAW_TU);
	int cur = awdl_sync_current_eaw(now, &state->sync) % SLOTS;
	uint8_t awdl_chan = awdl_chan_num(state->channel.master, state->channel.enc);
	uint16_t mask = 0;
	struct awdl_peer *peer;
	*valid = 0;
	awdl_peers_it_t it = awdl_peers_it_new(state->peers.peers);
	while (awdl_peers_it_next(it, &peer) == PEERS_OK) {
		if (!peer->is_valid || now - peer->last_update > PEER_FRESH_US)
			continue;
		(*valid)++;
		uint16_t m = 0;
		for (int i = 0; i < SLOTS; i++) {
			uint64_t t = now + ((i - cur + SLOTS) % SLOTS) * eaw_us + eaw_us / 2;
			int ps = awdl_sync_current_eaw(t + peer->sync_offset, &state->sync) % SLOTS;
			if (awdl_chan_num(peer->sequence[ps], state->channel.enc) == awdl_chan)
				m |= 1 << i;
		}
		/* At least two slots per period in common with each peer, one per
		 * half, also when it listens on the AWDL channel only twice (an idle
		 * Mac on another Wi-Fi channel: e.g. slots 2 and 10 only). */
		for (int half = 0; half < 2; half++) {
			uint16_t hm = m & (half ? 0xff00 : 0x00ff);
			if (hm & BASE_MASK)
				continue;
			for (int i = 0; i < SLOTS; i++)
				if (hm & (1 << i)) {
					mask |= 1 << i;
					break;
				}
		}
	}
	awdl_peers_it_free(it);
	return mask;
}

static void set_sequence(struct awdl_state *state, uint16_t mask) {
	for (int i = 0; i < SLOTS; i++)
		state->channel.sequence[i] = (mask & (1 << i)) ? state->channel.master : CHAN_NULL;
}

static void send_schedule(struct awdl_state *state, uint64_t now) {
	struct wnl_schedule_entry list[SLOTS];
	uint32_t tsf;
	uint64_t mono_ns;
	uint64_t eaw_us = ieee80211_tu_to_usec(EAW_TU);
	uint64_t lead = awdl_sync_next_aw_us(now, &state->sync);
	uint32_t next = (awdl_sync_current_eaw(now, &state->sync) + 1) % SLOTS;

	if (lead < MIN_LEAD_US) {
		lead += eaw_us;
		next = (next + 1) % SLOTS;
	}
	uint32_t sta = wnl_get_iface_freq(hop.wifi_ifindex);
	if (sta)
		hop.sta_freq = sta;
	for (int i = 0; i < SLOTS; i++) {
		bool awdl = awdl_chan_num(state->channel.sequence[i], state->channel.enc) != 0 || !sta;
		list[i] = awdl ? (struct wnl_schedule_entry) {hop.awdl_freq, 2, WNL_ROLE_RAW}
		               : (struct wnl_schedule_entry) {hop.sta_freq, 0, WNL_ROLE_STA};
	}
	if (wnl_get_mac_tsf(hop.wlan_ifindex, &tsf, &mono_ns) < 0)
		return;
	int64_t delta_us = (int64_t) (now + lead) - (int64_t) (mono_ns / 1000);
	uint32_t switch_tsf = tsf + (uint32_t) delta_us;
	if (wnl_set_channel_schedule(hop.wlan_ifindex, list, SLOTS, next, EAW_TU, switch_tsf) == 0)
		hop.last_send = now;
}

/*
 * The Wi-Fi STA may change band or channel while AWDL runs (band steering,
 * roaming). The driver applies CHANNEL_HOPPING only when the interface comes
 * up (wonder_start), but channel schedules take effect at once. So once a
 * second: with hopping on, a STA that no longer conflicts gets AWDL in every
 * slot until it does again; with hopping off, a conflict can only be noted
 * (it takes effect at the next AWDL start). Two consistent checks are needed
 * (a roam briefly reads as no channel).
 */
static void follow_wifi(uint64_t now) {
	if (!hop.active || now - hop.last_check < RESEND_US)
		return;
	hop.last_check = now;
	char value[PROP_VALUE_MAX] = "";
	if (__system_property_get("debug.miairdrop.xos_hoptest", value) > 0)
		hopping_test = atoi(value); /* research switch, also while running */
	if (!hop.wifi_ifindex)
		hop.wifi_ifindex = if_nametoindex(WIFI_IFNAME);
	uint32_t sta = hop.wifi_ifindex ? wnl_get_iface_freq(hop.wifi_ifindex) : 0;
	if (!sta)
		hop.wifi_ifindex = if_nametoindex(WIFI_IFNAME); /* wlan0 may be recreated */
	bool conflict = conflicts(sta) && hopping_test != 2;
	if (conflict == hop.conflict) {
		hop.flips = 0;
		return;
	}
	if (++hop.flips < 2)
		return;
	hop.flips = 0;
	hop.conflict = conflict;
	if (conflict)
		hop.sta_freq = sta;
	if (hop.enabled)
		log_info("channel hopping: Wi-Fi now %u MHz, %s", sta, conflict ? "sharing the radio" : "AWDL in all slots");
	else if (conflict)
		log_info("channel hopping: Wi-Fi now %u MHz; sharing starts with the next AWDL start", sta);
}

void hopping_tick(struct awdl_state *state, uint64_t now) {
	follow_wifi(now);
	if (!hop.enabled)
		return;
	uint64_t eaw_us = ieee80211_tu_to_usec(EAW_TU);
	/* Our unicast data answers peers' unicast; multicast (mDNS) does not count. */
	uint64_t traffic = state->stats.tx_data_unicast;
	if (traffic != hop.last_traffic) {
		hop.last_traffic = traffic;
		hop.busy_until = now + BUSY_US;
	}
	int valid;
	uint16_t mask = BASE_MASK | peer_slots(state, now, &valid);
	const char *why = NULL;
	if (now < hop.busy_until)
		why = "transfer";
	else if (!valid)
		why = "no peer";
	else if (now - hop.last_discover >= DISCOVER_US)
		hop.last_discover = now;
	/* half a period: a peer on the AWDL channel at all listens in each half */
	if (now - hop.last_discover < SLOTS / 2 * eaw_us)
		why = why ? why : "discovery";
	if (!hop.conflict)
		why = "no conflict";
	if (hopping_test == 1)
		why = "test";
	if (why)
		mask = 0xffff;
	bool changed = mask != hop.mask || !hop.last_send;
	if (changed) {
		hop.mask = mask;
		set_sequence(state, mask);
		bool discovery = (why && !strcmp(why, "discovery")) || (hop.why && !strcmp(hop.why, "discovery"));
		if (why != hop.why && !discovery)
			log_info("channel hopping: AWDL in %s slots (%s)", why ? "all" : "6+ of 16", why ? why : "idle");
		log_debug("channel hopping: AWDL slots %04x", mask);
	}
	hop.why = why;
	if (changed || now - hop.last_send >= RESEND_US)
		send_schedule(state, now);
	if (hopping_log && now - hop.last_log >= 2000000) {
		static char report[4096];
		hop.last_log = now;
		int err = wnl_get_channel_status(hop.wlan_ifindex, report, sizeof(report));
		log_info("channel status (%d): %s", err, report);
	}
}
