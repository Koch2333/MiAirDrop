/*
 * OWL: an open Apple Wireless Direct Link (AWDL) implementation
 * Copyright (C) 2018  The Open Wireless Link Project
 * Copyright (C) 2018  Milan Stute
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef OWL_CORE_H
#define OWL_CORE_H

#include <stdbool.h>
#include <ev.h>

#include "state.h"
#include "circular_buffer.h"
#include "io.h"

struct ev_state {
	struct ev_loop *loop;
	ev_timer mif_timer, psf_timer, tx_timer, tx_mcast_timer, chan_timer, peer_timer;
	ev_io read_wlan, read_host;
};

struct daemon_state {
	struct io_state io;
	struct awdl_state awdl_state;
	struct ieee80211_state ieee80211_state;
	struct ev_state ev_state;
	struct buf *next;
	cbuf_handle_t tx_queue_multicast;
	const char *dump;
};

int awdl_init(struct daemon_state *state, const char *wlan, const char *host, struct awdl_chan chan, const char *dump);

void awdl_free(struct daemon_state *state);

void awdl_schedule(struct ev_loop *loop, struct daemon_state *state);

void awdl_stop_schedule(struct ev_loop *loop, struct daemon_state *state);

void wlan_device_ready(struct ev_loop *loop, ev_io *handle, int revents);

void host_device_ready(struct ev_loop *loop, ev_io *handle, int revents);

void awdl_receive_frame(struct daemon_state *state, const uint8_t *buf, int len);

void awdl_send_action(struct daemon_state *state, enum awdl_action_type type);

void awdl_send_psf(struct ev_loop *loop, ev_timer *handle, int revents);

void awdl_send_mif(struct ev_loop *loop, ev_timer *handle, int revents);

void awdl_send_unicast(struct ev_loop *loop, ev_timer *timer, int revents);

void awdl_send_multicast(struct ev_loop *loop, ev_timer *timer, int revents);

extern bool core_tlv_dump;
extern bool core_no_rebuild;
extern int core_tx_amsdu;
/* Peers can be reached: one is set up in the firmware (or it is long enough
 * since the start to assume so). */
bool core_awdl_ready(void);
extern bool core_pkt_log;
void core_pkt_log_reset(void);

/* mDNS goodbye for our AirDrop records to every peer (before stopping). */
void awdl_send_goodbyes(struct ev_loop *loop, struct daemon_state *state);

int awdl_send_data(const struct buf *buf, const struct io_state *io_state,
                   struct awdl_state *awdl_state, struct ieee80211_state *ieee80211_state);

void awdl_switch_channel(struct ev_loop *loop, ev_timer *handle, int revents);

void awdl_clean_peers(struct ev_loop *loop, ev_timer *timer, int revents);

void awdl_print_stats(struct daemon_state *state);



#endif /* OWL_CORE_H */
