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

#include "core.h"

#include <stdlib.h>
#include <arpa/inet.h>
#include "netutils.h"

#include "log.h"
#include "wire.h"
#include "rx.h"
#include "tx.h"
#include "schedule.h"
#include "station.h"
#include "mdns_bridge.h"
#include "hopping.h"

/* Android port: frames come from io.c's raw socket instead of libpcap, and
 * the engine runs inside xos_bridge, so no frame dump file or signal handler. */
#define WLAN_FRAME_MAX 65535

#define ETHER_LENGTH 14
#define ETHER_DST_OFFSET 0
#define ETHER_SRC_OFFSET 6
#define ETHER_ETHERTYPE_OFFSET 12

#define POLL_NEW_UNICAST 0x1
#define POLL_NEW_MULTICAST 0x2

static void ev_timer_rearm(struct ev_loop *loop, ev_timer *timer, double in) {
	ev_timer_stop(loop, timer);
	ev_timer_set(timer, in, 0.);
	ev_timer_start(loop, timer);
}

void wlan_device_ready(struct ev_loop *loop, ev_io *handle, int revents) {
	struct daemon_state *state = handle->data;
	static uint8_t frame[WLAN_FRAME_MAX];
	int len = wlan_recv(&state->io, frame, sizeof(frame));
	if (len > 0) {
		awdl_receive_frame(state, frame, len);
		ev_feed_event(loop, handle, revents);
	}
}

/* Research aid (debug.miairdrop.xos_pktlog=1): TCP packets in both
 * directions, the first 80 of a session. */
bool core_pkt_log;
static int pkt_logged;

static void log_pkt(const char *dir, const uint8_t *eth, int len) {
	if (!core_pkt_log || pkt_logged >= 160 || len < 14 + 40 + 20)
		return;
	if (eth[12] != 0x86 || eth[13] != 0xdd || eth[14 + 6] != 6)
		return;
	const uint8_t *ip = eth + 14, *tcp = ip + 40;
	char src[INET6_ADDRSTRLEN], dst[INET6_ADDRSTRLEN];
	inet_ntop(AF_INET6, ip + 8, src, sizeof(src));
	inet_ntop(AF_INET6, ip + 24, dst, sizeof(dst));
	pkt_logged++;
	log_info("pkt %s %02x:%02x:%02x:%02x:%02x:%02x %s:%u -> %s:%u flags=0x%02x", dir,
	         eth[0], eth[1], eth[2], eth[3], eth[4], eth[5], src, tcp[0] << 8 | tcp[1], dst,
	         tcp[2] << 8 | tcp[3], tcp[13]);
}

void core_pkt_log_reset(void) {
	pkt_logged = 0;
}

static unsigned multicast_dropped;
static unsigned rx_errors[16]; /* by result + 8 of awdl_rx (enum RX_RESULT) */
static uint64_t next_since; /* when state->next was read from the host */
static unsigned next_tries;

static int poll_host_device(struct daemon_state *state) {
	struct buf *buf = NULL;
	int result = 0;
	/* Unicast must not wait for multicast: AWDL sends multicast only in some
	 * slots, and at start Android's mDNS and IPv6 bursts can fill the queue
	 * for seconds, which would hold back e.g. the AirDrop server's TLS reply.
	 * A full queue drops its oldest frame instead (mDNS repeats itself). */
	while (!state->next) {
		buf = buf_new_owned(ETHER_MAX_LEN);
		int len = buf_len(buf);
		if (host_recv(&state->io, (uint8_t *) buf_data(buf), &len) < 0) {
			goto wire_error;
		} else {
			bool is_multicast;
			struct ether_addr dst;
			buf_take(buf, buf_len(buf) - len);
			READ_ETHER_ADDR(buf, ETHER_DST_OFFSET, &dst);
			is_multicast = dst.ether_addr_octet[0] & 0x01;
			if (is_multicast) {
				bridge_host_packet(buf_data(buf), buf_len(buf));
				if (circular_buf_full(state->tx_queue_multicast)) {
					void *oldest;
					circular_buf_get(state->tx_queue_multicast, &oldest, 0);
					buf_free(oldest);
					multicast_dropped++;
				}
				circular_buf_put(state->tx_queue_multicast, buf);
				result |= POLL_NEW_MULTICAST;
			} else { /* unicast */
				log_pkt("tx", buf_data(buf), buf_len(buf));
				next_since = clock_time_us();
				next_tries = 0;
				state->next = buf;
				result |= POLL_NEW_UNICAST;
			}
		}
	}
	return result;
wire_error:
	if (buf)
		buf_free(buf);
	return result;
}

void host_device_ready(struct ev_loop *loop, ev_io *handle, int revents) {
	(void) loop;
	(void) revents; /* should always be EV_READ */
	struct daemon_state *state = handle->data;

	int poll_result = poll_host_device(state); /* fill TX queues */
	if (poll_result & POLL_NEW_MULTICAST)
		awdl_send_multicast(loop, &state->ev_state.tx_mcast_timer, 0);
	if (poll_result & POLL_NEW_UNICAST)
		awdl_send_unicast(loop, &state->ev_state.tx_timer, 0);
}

/*
 * A-MSDU remainders. The Wonder firmware delivers a received A-MSDU (macOS
 * bundles up to four TCP segments into one) without its first part: what
 * arrives is a buffer that starts inside the first subframe, 8 bytes before
 * the end of its TCP header (the timestamp option), followed by that
 * segment's payload and the remaining subframes, complete. Before, the
 * driver dropped these as malformed, so most of what a Mac sent was lost and
 * its TCP crawled. The complete subframes are delivered as they are; the
 * first segment is rebuilt from the second one's headers when its length is
 * certain, otherwise left to TCP retransmission.
 */
static const uint8_t awdl_llc[8] = {0xaa, 0xaa, 0x03, 0x00, 0x17, 0xf2, 0x08, 0x00};
static struct {
	unsigned pieces, subframes, rebuilt, skipped;
} piece_stats;

static uint16_t csum_add(uint32_t sum, const uint8_t *p, int len) {
	for (int i = 0; i + 1 < len; i += 2)
		sum += p[i] << 8 | p[i + 1];
	if (len & 1)
		sum += p[len - 1] << 8;
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return sum;
}

/* Next expected TCP sequence number per received flow (Ethernet frames as
 * delivered to the host), to place a first segment exactly. */
#define TCP_FLOWS 8
static struct tcp_flow {
	bool used;
	uint8_t key[16 + 4]; /* source address, source and destination port */
	uint32_t next;
} tcp_flows[TCP_FLOWS];
static unsigned tcp_flow_victim;
bool core_no_rebuild; /* research: debug.miairdrop.xos_norebuild=1 */

static struct tcp_flow *tcp_flow(const uint8_t *ip6, const uint8_t *tcp, bool create) {
	uint8_t key[20];
	memcpy(key, ip6 + 8, 16);
	memcpy(key + 16, tcp, 4);
	for (int i = 0; i < TCP_FLOWS; i++)
		if (tcp_flows[i].used && !memcmp(tcp_flows[i].key, key, sizeof(key)))
			return &tcp_flows[i];
	if (!create)
		return NULL;
	struct tcp_flow *f = &tcp_flows[tcp_flow_victim++ % TCP_FLOWS];
	f->used = false;
	memcpy(f->key, key, sizeof(key));
	return f;
}

static void track_tcp(const uint8_t *eth, int len) {
	if (len < 14 + 40 + 20 || eth[12] != 0x86 || eth[13] != 0xdd)
		return;
	const uint8_t *ip = eth + 14, *tcp = ip + 40;
	int plen = ip[4] << 8 | ip[5];
	if (ip[6] != 6 || 40 + plen > len - 14 || plen < 20)
		return;
	int data = plen - (tcp[12] >> 4) * 4;
	if (data <= 0)
		return;
	uint32_t end = ((uint32_t) tcp[4] << 24 | tcp[5] << 16 | tcp[6] << 8 | tcp[7]) + data;
	struct tcp_flow *f = tcp_flow(ip, tcp, true);
	if (!f->used || (int32_t) (end - f->next) > 0)
		f->next = end;
	f->used = true;
}

static void deliver(struct daemon_state *state, const uint8_t *subframes, int len) {
	struct buf *data_arr[AWDL_RX_MAX_SUBFRAMES];
	struct buf **data = &data_arr[0];
	const struct buf *frame = buf_new_const(subframes, len);
	awdl_rx_data_amsdu(frame, &data, NULL, NULL, &state->awdl_state);
	buf_free(frame);
	for (struct buf **d = &data_arr[0]; d < data; d++) {
		track_tcp(buf_data(*d), buf_len(*d));
		host_send(&state->io, buf_data(*d), buf_len(*d));
		buf_free(*d);
		piece_stats.subframes++;
	}
}

/* Subframe 1 rebuilt as an A-MSDU subframe: header of subframe 2 (at s2)
 * with its own length, sequence number and TCP timestamps. */
static void rebuild_first(struct daemon_state *state, const uint8_t *body, int plen1, const uint8_t *s2) {
	/* s2: DA SA len | LLC 8 | AWDL 8 | IPv6 40 | TCP */
	const uint8_t *ip2 = s2 + 14 + 16, *tcp2 = ip2 + 40;
	uint32_t ts1 = (uint32_t) body[0] << 24 | body[1] << 16 | body[2] << 8 | body[3];
	uint32_t ts2 = (uint32_t) tcp2[24] << 24 | tcp2[25] << 16 | tcp2[26] << 8 | tcp2[27];
	if (ip2[0] >> 4 != 6 || ip2[6] != 6 || (tcp2[12] >> 4) != 8 || memcmp(tcp2 + 20, "\x01\x01\x08\x0a", 4) ||
	    ts2 - ts1 > 100000) { /* the 8 bytes must be this flow's TCP timestamps */
		piece_stats.skipped++;
		return;
	}
	static uint8_t f[14 + 16 + 40 + 32 + 2048];
	if (plen1 > 2048) {
		piece_stats.skipped++;
		return;
	}
	uint16_t sub_len = 16 + 40 + 32 + plen1;
	memcpy(f, s2, 12);
	f[12] = sub_len >> 8;
	f[13] = sub_len;
	memcpy(f + 14, s2 + 14, 16); /* LLC + AWDL data header */
	uint8_t *ip = f + 30, *tcp = ip + 40;
	memcpy(ip, ip2, 40);
	ip[4] = (32 + plen1) >> 8;
	ip[5] = 32 + plen1;
	memcpy(tcp, tcp2, 32);
	uint32_t seq = (uint32_t) tcp2[4] << 24 | tcp2[5] << 16 | tcp2[6] << 8 | tcp2[7];
	seq -= plen1;
	tcp[4] = seq >> 24;
	tcp[5] = seq >> 16;
	tcp[6] = seq >> 8;
	tcp[7] = seq;
	memcpy(tcp + 24, body, 8); /* TSval, TSecr */
	memcpy(tcp + 32, body + 8, plen1);
	tcp[16] = tcp[17] = 0;
	uint8_t pseudo[8] = {0, 0, (32 + plen1) >> 8, (32 + plen1) & 0xff, 0, 0, 0, 6};
	uint32_t sum = csum_add(0, ip + 8, 32);
	sum = csum_add(sum, pseudo, 8);
	sum = csum_add(sum, tcp, 32 + plen1);
	uint16_t c = ~sum;
	tcp[16] = c >> 8;
	tcp[17] = c;
	deliver(state, f, 14 + sub_len);
	piece_stats.rebuilt++;
}

static bool rx_piece(struct daemon_state *state, const uint8_t *buf, int len) {
	if (len < 8)
		return false;
	int rl = buf[2] | buf[3] << 8;
	if (len < rl + 24)
		return false;
	const uint8_t *body = buf + rl;
	int blen = len - rl;
	uint16_t fc = body[0] | body[1] << 8;
	int type = (fc >> 2) & 3;
	if (!((fc & 3) || type == 1 || type == 3))
		return false;
	piece_stats.pieces++;
	/* first complete subframe: DA = us, then LLC/SNAP of AWDL 14 bytes on */
	const uint8_t *self = (const uint8_t *) &state->awdl_state.self_address;
	int o;
	for (o = 8; o + 30 + 72 <= blen; o++)
		if (!memcmp(body + o, self, 6) && !memcmp(body + o + 14, awdl_llc, 8))
			break;
	if (o + 30 + 72 > blen) {
		piece_stats.skipped++;
		return true; /* a lone first subframe: no header to rebuild it from */
	}
	/* Segment 1's payload is body[8, o) followed by 0-3 padding bytes, so
	 * its length cannot be read from the buffer. It starts where the flow's
	 * data received so far ends: length = seq2 - next. Rebuilt only when that
	 * length and its padding fill the gap exactly; otherwise TCP retransmits
	 * it. (Assuming the second segment's length corrupted the stream when the
	 * first was shorter: TLS failed with a bad record MAC.) */
	const uint8_t *s2 = body + o;
	const uint8_t *ip2 = s2 + 30, *tcp2 = ip2 + 40;
	uint32_t seq2 = (uint32_t) tcp2[4] << 24 | tcp2[5] << 16 | tcp2[6] << 8 | tcp2[7];
	struct tcp_flow *f = ip2[6] == 6 ? tcp_flow(ip2, tcp2, false) : NULL;
	int x = o - 8;
	int plen1 = f && f->used ? (int32_t) (seq2 - f->next) : -1;
	int pad = (4 - (102 + plen1) % 4) % 4;
	if (!core_no_rebuild && plen1 > 0 && plen1 + pad == x)
		rebuild_first(state, body, plen1, s2);
	else
		piece_stats.skipped++;
	deliver(state, s2, blen - o);
	return true;
}

void awdl_receive_frame(struct daemon_state *state, const uint8_t *buf, int len) {
	int result;
	if (rx_piece(state, buf, len))
		return;
	const struct buf *frame = buf_new_const(buf, len);
	struct buf *data_arr[AWDL_RX_MAX_SUBFRAMES];
	struct buf **data = &data_arr[0];
	result = awdl_rx(frame, &data, &state->awdl_state);
	/* Frames decoded before an error (e.g. a broken A-MSDU subframe) are
	 * still delivered, and always freed. */
	for (struct buf **data_start = &data_arr[0]; data_start < data; data_start++) {
		log_pkt("rx", buf_data(*data_start), buf_len(*data_start));
		track_tcp(buf_data(*data_start), buf_len(*data_start));
		host_send(&state->io, buf_data(*data_start), buf_len(*data_start));
		buf_free(*data_start);
	}
	if (result != RX_OK && result + 8 >= 0 && result + 8 < 16)
		rx_errors[result + 8]++;
	if (result < RX_OK) {
		log_debug("unhandled frame (%d)", result);
		state->awdl_state.stats.rx_unknown++;
	}
	buf_free(frame);
	bridge_flush(&state->io);
}

int awdl_send_data(const struct buf *buf, const struct io_state *io_state,
                   struct awdl_state *awdl_state, struct ieee80211_state *ieee80211_state) {
	uint8_t awdl_data[65535];
	int awdl_data_len;
	uint16_t ethertype;
	struct ether_addr src, dst;
	uint64_t now;
	uint16_t period, slot, tu;

	READ_BE16(buf, ETHER_ETHERTYPE_OFFSET, &ethertype);
	READ_ETHER_ADDR(buf, ETHER_DST_OFFSET, &dst);
	READ_ETHER_ADDR(buf, ETHER_SRC_OFFSET, &src);

	buf_strip(buf, ETHER_LENGTH);
	awdl_data_len = awdl_init_full_data_frame(awdl_data, &src, &dst,
	                                          buf_data(buf), buf_len(buf),
	                                          awdl_state, ieee80211_state);
	now = clock_time_us();
	period = awdl_sync_current_eaw(now, &awdl_state->sync) / AWDL_CHANSEQ_LENGTH;
	slot = awdl_sync_current_eaw(now, &awdl_state->sync) % AWDL_CHANSEQ_LENGTH;
	tu = awdl_sync_next_aw_tu(now, &awdl_state->sync);
	log_trace("Send data (len %d) to %s (%u.%u.%u)", awdl_data_len,
	          ether_ntoa(&dst), period, slot, tu);
	awdl_state->stats.tx_data++;
	if (wlan_send(io_state, awdl_data, awdl_data_len) < 0)
		return TX_FAIL;
	return TX_OK;

wire_error:
	return TX_FAIL;
}

void awdl_send_action(struct daemon_state *state, enum awdl_action_type type) {
	uint8_t buf[65535];
	int len;

	len = awdl_init_full_action_frame(buf, &state->awdl_state, &state->ieee80211_state, type);
	if (len < 0)
		return;
	/* Our AirDrop records ride in every action frame (stock library behaviour). */
	len += bridge_append_tlvs(buf + len, sizeof(buf) - len);
	log_trace("send %s", awdl_frame_as_str(type));
	wlan_send(&state->io, buf, len);

	state->awdl_state.stats.tx_action++;
}

void awdl_send_psf(struct ev_loop *loop, ev_timer *handle, int revents) {
	(void) loop;
	(void) revents;
	awdl_send_action(handle->data, AWDL_ACTION_PSF);
}

void awdl_send_mif(struct ev_loop *loop, ev_timer *timer, int revents) {
	(void) revents;
	struct daemon_state *state = timer->data;
	struct awdl_state *awdl_state = &state->awdl_state;
	uint64_t now, next_aw, eaw_len;

	now = clock_time_us();
	next_aw = awdl_sync_next_aw_us(now, &awdl_state->sync);
	eaw_len = awdl_state->sync.presence_mode * awdl_state->sync.aw_period;

	/* Schedule MIF in middle of sequence (if non-zero) */
	if (awdl_chan_num(awdl_state->channel.current, awdl_state->channel.enc) > 0)
		awdl_send_action(state, AWDL_ACTION_MIF);

	/* schedule next in the middle of EAW */
	ev_timer_rearm(loop, timer, usec_to_sec(next_aw + ieee80211_tu_to_usec(eaw_len / 2)));
}

/*
 * TX A-MSDU: when the next unicast frame can go out and more frames for the
 * same peer are already queued on the host interface, they are sent as one
 * A-MSDU (as macOS does towards us). Every injected frame costs a preamble,
 * contention and an ACK; without aggregation the phone sent about 3 MB/s.
 * Frames for another destination, or that do not fit, become the next frame.
 * core_tx_amsdu is the A-MSDU size limit in bytes (subframes incl. headers and
 * padding), 0 to disable: debug.miairdrop.xos_amsdu, default 11000; each
 * peer's own limit (station_max_amsdu) applies below it.
 */
int core_tx_amsdu = 11000;
static unsigned tx_amsdu_frames, tx_amsdu_msdus;

#define AMSDU_MAX_SUBFRAMES 8
#define AMSDU_MIN_FRAME 512

static int amsdu_subframe_len(int eth_len) {
	return 14 + 8 + 8 + (eth_len - ETHER_LENGTH); /* DA SA len | LLC | AWDL data | payload */
}

static void send_amsdu(struct daemon_state *state, struct buf **frames, int n) {
	static uint8_t out[65535];
	struct awdl_state *awdl_state = &state->awdl_state;
	struct ieee80211_state *ieee = &state->ieee80211_state;
	struct ether_addr src, dst;
	read_ether_addr(frames[0], ETHER_DST_OFFSET, &dst);
	read_ether_addr(frames[0], ETHER_SRC_OFFSET, &src);
	uint8_t *ptr = out;
	ptr += ieee80211_init_radiotap_header(ptr);
	int hl = ieee80211_init_awdl_data_hdr(ptr, &src, &dst, ieee);
	ptr[hl - 2] |= 0x80; /* QoS control: A-MSDU present */
	ptr += hl;
	for (int i = 0; i < n; i++) {
		const uint8_t *eth = buf_data(frames[i]);
		int plen = buf_len(frames[i]) - ETHER_LENGTH;
		uint16_t sublen = 8 + 8 + plen;
		uint16_t ethertype = eth[12] << 8 | eth[13];
		memcpy(ptr, eth, 12); /* DA, SA of this subframe */
		ptr[12] = sublen >> 8;
		ptr[13] = sublen;
		ptr += 14;
		ptr += llc_init_awdl_hdr(ptr);
		int dl = awdl_init_data(ptr, awdl_state);
		ptr[6] = ethertype >> 8;
		ptr[7] = ethertype;
		ptr += dl;
		memcpy(ptr, eth + ETHER_LENGTH, plen);
		ptr += plen;
		if (i + 1 < n) { /* every subframe but the last is padded to 4 bytes */
			int pad = (4 - (14 + sublen) % 4) % 4;
			memset(ptr, 0, pad);
			ptr += pad;
		}
	}
	if (ieee->fcs)
		ptr += ieee80211_add_fcs(out, ptr);
	awdl_state->stats.tx_data += n;
	wlan_send(&state->io, out, ptr - out);
	tx_amsdu_frames++;
	tx_amsdu_msdus += n;
}

/* Collect queued unicast frames for the same destination after state->next.
 * Returns the number of frames in batch; *rest is a frame to send next. */
static int collect_batch(struct daemon_state *state, struct buf **batch, struct buf **rest) {
	int n = 1, size = amsdu_subframe_len(buf_len(state->next));
	batch[0] = state->next;
	*rest = NULL;
	/* Small frames (TCP ACKs while receiving) go out one by one: bundling
	 * them slowed transfers from a Mac by a fifth (7.3-7.6 vs 9.2 MB/s). */
	if (core_tx_amsdu <= 0 || buf_len(state->next) < AMSDU_MIN_FRAME)
		return 1;
	const uint8_t *dst0 = buf_data(state->next);
	int limit = station_max_amsdu((const struct ether_addr *) dst0);
	if (limit > core_tx_amsdu)
		limit = core_tx_amsdu;
	while (n < AMSDU_MAX_SUBFRAMES) {
		struct buf *buf = buf_new_owned(ETHER_MAX_LEN);
		int len = buf_len(buf);
		if (host_recv(&state->io, (uint8_t *) buf_data(buf), &len) < 0) {
			buf_free(buf);
			break;
		}
		buf_take(buf, buf_len(buf) - len);
		const uint8_t *eth = buf_data(buf);
		if (eth[0] & 0x01) { /* multicast: to its own queue */
			bridge_host_packet(buf_data(buf), buf_len(buf));
			if (circular_buf_full(state->tx_queue_multicast)) {
				void *oldest;
				circular_buf_get(state->tx_queue_multicast, &oldest, 0);
				buf_free(oldest);
				multicast_dropped++;
			}
			circular_buf_put(state->tx_queue_multicast, buf);
			continue;
		}
		log_pkt("tx", eth, buf_len(buf));
		int sub = amsdu_subframe_len(len);
		int padded = (size + 3) & ~3;
		if (memcmp(eth, dst0, 6) || len < AMSDU_MIN_FRAME || padded + sub > limit) {
			*rest = buf;
			break;
		}
		size = padded + sub;
		batch[n++] = buf;
	}
	return n;
}

void awdl_send_unicast(struct ev_loop *loop, ev_timer *timer, int revents) {
	(void) revents;
	struct daemon_state *state = timer->data;
	struct awdl_state *awdl_state = &state->awdl_state;
	uint64_t now = clock_time_us();
	double in = 0;

	if (state->next) { /* we have something to send */
		struct awdl_peer *peer;
		struct ether_addr dst;
		read_ether_addr(state->next, ETHER_DST_OFFSET, &dst);
		if (compare_ether_addr(&dst, &awdl_state->self_address) == 0) {
			/* send back to self */
			host_send(&state->io, buf_data(state->next), buf_len(state->next));
			buf_free(state->next);
			state->next = NULL;
		} else if (awdl_peer_get(awdl_state->peers.peers, &dst, &peer) < 0) {
			log_info("Drop frame to non-peer %s", ether_ntoa(&dst));
			buf_free(state->next);
			state->next = NULL;
		} else {
			in = awdl_can_send_unicast_in(awdl_state, peer, now, AWDL_UNICAST_GUARD_TU);
			next_tries++;
			if (in == 0) { /* send now */
				if (core_pkt_log && pkt_logged < 160) {
					pkt_logged++;
					log_info("pkt sent after %llu ms, %u tries", (unsigned long long) (now - next_since) / 1000,
					         next_tries);
				}
				struct buf *batch[AMSDU_MAX_SUBFRAMES], *rest;
				int n = collect_batch(state, batch, &rest);
				if (n > 1)
					send_amsdu(state, batch, n);
				else
					awdl_send_data(state->next, &state->io, &state->awdl_state, &state->ieee80211_state);
				for (int i = 0; i < n; i++)
					buf_free(batch[i]);
				state->next = rest;
				if (rest) {
					next_since = clock_time_us();
					next_tries = 0;
				}
				state->awdl_state.stats.tx_data_unicast++;
			} else { /* try later */
				if (in < 0) /* we are at the end of slot but within guard */
					in = -in + usec_to_sec(ieee80211_tu_to_usec(AWDL_UNICAST_GUARD_TU));
			}
		}
	}

	/* rearm if more unicast frames available */
	if (state->next) {
		log_trace("awdl_send_unicast: retry in %lu TU", ieee80211_usec_to_tu(sec_to_usec(in)));
		ev_timer_rearm(loop, timer, in);
	} else {
		/* poll for more frames to keep queue full */
		ev_feed_event(loop, &state->ev_state.read_host, 0);
	}
}

void awdl_send_multicast(struct ev_loop *loop, ev_timer *timer, int revents) {
	(void) revents;
	struct daemon_state *state = timer->data;
	struct awdl_state *awdl_state = &state->awdl_state;
	uint64_t now = clock_time_us();
	double in = 0;

	if (!circular_buf_empty(state->tx_queue_multicast)) { /* we have something to send */
		in = awdl_can_send_in(awdl_state, now, AWDL_MULTICAST_GUARD_TU);
		if (awdl_is_multicast_eaw(awdl_state, now) && (in == 0)) { /* we can send now */
			void *next;
			circular_buf_get(state->tx_queue_multicast, &next, 0);
			awdl_send_data((struct buf *) next, &state->io, &state->awdl_state, &state->ieee80211_state);
			buf_free(next);
			state->awdl_state.stats.tx_data_multicast++;
		} else { /* try later */
			if (in == 0) /* try again next EAW */
				in = usec_to_sec(ieee80211_tu_to_usec(64));
			else if (in < 0) /* we are at the end of slot but within guard */
				in = -in + usec_to_sec(ieee80211_tu_to_usec(AWDL_MULTICAST_GUARD_TU));
		}
	}

	/* rearm if more multicast frames available */
	if (!circular_buf_empty(state->tx_queue_multicast)) {
		log_trace("awdl_send_multicast: retry in %lu TU", ieee80211_usec_to_tu(sec_to_usec(in)));
		ev_timer_rearm(loop, timer, in);
	} else {
		/* poll for more frames to keep queue full */
		ev_feed_event(loop, &state->ev_state.read_host, 0);
	}
}

#define MAX_GOODBYES 8
#define GOODBYE_ROUNDS 2
#define GOODBYE_GAP_US 600000 /* peers listen on our channel only part of the time */
static struct {
	uint8_t *frame;      /* Ethernet frame, malloc'd */
	int len;
	int left;            /* sends still to do */
	uint64_t not_before; /* next send, clock_time_us */
} goodbyes[MAX_GOODBYES];
static ev_timer goodbye_timer;

/* Sends each unicast goodbye GOODBYE_ROUNDS times, whenever its peer is
 * available and GOODBYE_GAP_US after the previous send. */
static void send_goodbyes(struct ev_loop *loop, ev_timer *timer, int revents) {
	(void) revents;
	struct daemon_state *state = timer->data;
	uint64_t now = clock_time_us();
	double next = -1;
	for (int i = 0; i < MAX_GOODBYES; i++) {
		struct awdl_peer *peer = NULL;
		struct ether_addr dst;
		double in;
		if (!goodbyes[i].frame)
			continue;
		memcpy(&dst, goodbyes[i].frame, ETHER_ADDR_LEN);
		if (awdl_peer_get(state->awdl_state.peers.peers, &dst, &peer) < 0) {
			goodbyes[i].left = 0;
		} else if (now < goodbyes[i].not_before) {
			in = usec_to_sec(goodbyes[i].not_before - now);
			if (next < 0 || in < next)
				next = in;
			continue;
		} else if ((in = awdl_can_send_unicast_in(&state->awdl_state, peer, now,
		                                          AWDL_UNICAST_GUARD_TU)) == 0) {
			struct buf *copy = buf_new_owned(goodbyes[i].len);
			memcpy((uint8_t *) buf_data(copy), goodbyes[i].frame, goodbyes[i].len);
			awdl_send_data(copy, &state->io, &state->awdl_state, &state->ieee80211_state);
			buf_free(copy);
			goodbyes[i].left--;
			goodbyes[i].not_before = now + GOODBYE_GAP_US;
		} else {
			if (in < 0)
				in = -in + usec_to_sec(ieee80211_tu_to_usec(AWDL_UNICAST_GUARD_TU));
			if (next < 0 || in < next)
				next = in;
			continue;
		}
		if (goodbyes[i].left <= 0) {
			free(goodbyes[i].frame);
			goodbyes[i].frame = NULL;
		} else {
			in = usec_to_sec(GOODBYE_GAP_US);
			if (next < 0 || in < next)
				next = in;
		}
	}
	if (next >= 0) {
		ev_timer_set(timer, next, 0);
		ev_timer_start(loop, timer);
	}
}

void awdl_send_goodbyes(struct ev_loop *loop, struct daemon_state *state) {
	uint8_t frame[1500];
	struct awdl_peer *peer;
	int n = 0, len;
	awdl_peers_it_t it = awdl_peers_it_new(state->awdl_state.peers.peers);
	while (n < MAX_GOODBYES && awdl_peers_it_next(it, &peer) == PEERS_OK) {
		len = bridge_own_goodbye(frame, sizeof(frame), &state->awdl_state.self_address, &peer->addr);
		if (len <= 0)
			break;
		goodbyes[n].frame = malloc(len);
		if (!goodbyes[n].frame)
			break;
		memcpy(goodbyes[n].frame, frame, len);
		goodbyes[n].len = len;
		goodbyes[n].left = GOODBYE_ROUNDS;
		goodbyes[n].not_before = 0;
		n++;
	}
	awdl_peers_it_free(it);
	/* Multicast as well, twice: AWDL multicast is not acknowledged. */
	len = bridge_own_goodbye(frame, sizeof(frame), &state->awdl_state.self_address, NULL);
	for (int i = 0; len > 0 && i < 2 && !circular_buf_full(state->tx_queue_multicast); i++) {
		struct buf *copy = buf_new_owned(len);
		memcpy((uint8_t *) buf_data(copy), frame, len);
		circular_buf_put(state->tx_queue_multicast, copy);
	}
	if (len > 0)
		awdl_send_multicast(loop, &state->ev_state.tx_mcast_timer, 0);
	log_info("mdns bridge: goodbye to %d peers", n);
	goodbye_timer.data = state;
	ev_timer_init(&goodbye_timer, send_goodbyes, 0, 0);
	send_goodbyes(loop, &goodbye_timer, 0);
}

void awdl_switch_channel(struct ev_loop *loop, ev_timer *timer, int revents) {
	(void) revents;
	uint64_t now, next_aw;
	int slot;
	struct awdl_chan chan_new;
	int chan_num_new, chan_num_old;
	struct daemon_state *state = timer->data;
	struct awdl_state *awdl_state = &state->awdl_state;

	chan_num_old = awdl_chan_num(awdl_state->channel.current, awdl_state->channel.enc);

	now = clock_time_us();
	slot = awdl_sync_current_eaw(now, &awdl_state->sync) % AWDL_CHANSEQ_LENGTH;
	chan_new = awdl_state->channel.sequence[slot];
	chan_num_new = awdl_chan_num(awdl_state->channel.sequence[slot], awdl_state->channel.enc);

	if (chan_num_new && (chan_num_new != chan_num_old)) {
		log_debug("switch channel to %d (slot %d)", chan_num_new, slot);
		if (!state->io.wlan_is_file) {
			bool is_available;
			is_channel_available(state->io.wlan_ifindex, chan_num_new, &is_available);
			set_channel(state->io.wlan_ifindex, chan_num_new);
		}
		awdl_state->channel.current = chan_new;
	}

	hopping_tick(awdl_state, now);

	next_aw = awdl_sync_next_aw_us(now, &awdl_state->sync);

	ev_timer_rearm(loop, timer, usec_to_sec(next_aw));
}

/* Xiaomi additions on top of OWL's TLV handling: firmware stations and the
 * AWDL service discovery to mDNS bridge. */
/* Research aid (setprop debug.miairdrop.xos_tlvdump 1 before a start): logs
 * each distinct TLV a peer sends once, as hex. */
bool core_tlv_dump;

static void dump_tlv(const struct awdl_peer *peer, uint8_t type, const struct buf *val) {
	static struct {
		uint8_t addr[6];
		uint8_t type;
		uint32_t hash;
	} seen[256];
	static int next;
	const uint8_t *data = buf_data(val);
	int len = buf_len(val);
	uint32_t hash = 2166136261u;
	for (int i = 0; i < len; i++)
		hash = (hash ^ data[i]) * 16777619u;
	for (int i = 0; i < 256; i++)
		if (seen[i].type == type && seen[i].hash == hash && !memcmp(seen[i].addr, &peer->addr, 6))
			return;
	memcpy(seen[next].addr, &peer->addr, 6);
	seen[next].type = type;
	seen[next].hash = hash;
	next = (next + 1) % 256;
	char hex[2 * 96 + 1];
	for (int off = 0; off < len || off == 0; off += 96) {
		int n = len - off < 96 ? len - off : 96;
		for (int i = 0; i < n; i++)
			snprintf(hex + 2 * i, 3, "%02x", data[off + i]);
		hex[2 * (n > 0 ? n : 0)] = '\0';
		log_info("tlv %s type=%u len=%d off=%d %s", ether_ntoa(&peer->addr), type, len, off, hex);
		if (n <= 0)
			break;
	}
}

/* Peers can only be reached by unicast once the firmware has set them up
 * (station.c); advertising before that makes their first connection attempt
 * fail and wait for a TCP retransmit. */
#define READY_STATION_MS 400
#define READY_FALLBACK_US 1500000
static bool ready_armed;
static uint64_t ready_since_start;

bool core_awdl_ready(void) {
	if (!ready_armed)
		return false;
	return station_settled(READY_STATION_MS) || clock_time_us() - ready_since_start >= READY_FALLBACK_US;
}

static void engine_tlv_cb(struct awdl_peer *peer, uint8_t type, const struct buf *val,
                          struct awdl_state *state, void *arg) {
	if (core_tlv_dump)
		dump_tlv(peer, type, val);
	station_tlv_cb(peer, type, val, state, arg);
	bridge_frame_from(&peer->addr);
	if (type == 2) /* AWDL_SERVICE_RESPONSE_TLV */
		bridge_service_response(peer, val);
}

static void awdl_neighbor_add(struct awdl_peer *p, void *_io_state) {
	struct io_state *io_state = _io_state;
	neighbor_add_rfc4291(io_state->host_ifindex, &p->addr);
}

static void awdl_neighbor_remove(struct awdl_peer *p, void *_io_state) {
	struct io_state *io_state = _io_state;
	station_peer_removed(&p->addr);
	bridge_peer_removed(&p->addr);
	neighbor_remove_rfc4291(io_state->host_ifindex, &p->addr);
}

void awdl_clean_peers(struct ev_loop *loop, ev_timer *timer, int revents) {
	(void) loop;
	(void) revents; /* should always be EV_TIMER */
	uint64_t cutoff_time;
	struct daemon_state *state;

	state = (struct daemon_state *) timer->data;
	cutoff_time = clock_time_us() - state->awdl_state.peers.timeout;

	awdl_peers_remove(state->awdl_state.peers.peers, cutoff_time,
	                  state->awdl_state.peer_remove_cb, state->awdl_state.peer_remove_cb_data);

	/* TODO for now run election immediately after clean up; might consider seperate timer for this */
	awdl_election_run(&state->awdl_state.election, &state->awdl_state.peers);

	ev_timer_again(loop, timer);
}

void awdl_print_stats(struct daemon_state *state) {
	struct awdl_stats *stats = &state->awdl_state.stats;

	log_info("STATISTICS");
	log_info(" TX action %llu, data %llu, unicast %llu, multicast %llu",
	         stats->tx_action, stats->tx_data, stats->tx_data_unicast, stats->tx_data_multicast);
	log_info(" RX action %llu, data %llu, unknown %llu",
	         stats->rx_action, stats->rx_data, stats->rx_unknown);
	log_info(" host multicast dropped (queue full) %u", multicast_dropped);
	multicast_dropped = 0;
	char errs[160];
	int n = 0;
	for (unsigned i = 0; i < sizeof(rx_errors) / sizeof(rx_errors[0]); i++)
		if (rx_errors[i])
			n += snprintf(errs + n, sizeof(errs) - n, " %d:%u", (int) i - 8, rx_errors[i]);
	errs[n] = '\0';
	log_info(" TX A-MSDU frames %u carrying %u MSDUs (limit %d bytes)", tx_amsdu_frames, tx_amsdu_msdus,
	         core_tx_amsdu);
	log_info(" A-MSDU remainders %u: subframes %u, first rebuilt %u, skipped %u", piece_stats.pieces,
	         piece_stats.subframes, piece_stats.rebuilt, piece_stats.skipped);
	log_info(" RX not delivered, by result:%s", n ? errs : " none");
	memset(rx_errors, 0, sizeof(rx_errors));
}

int awdl_init(struct daemon_state *state, const char *wlan, const char *host, struct awdl_chan chan, const char *dump) {
	int err;
	char hostname[HOST_NAME_LENGTH_MAX + 1];

	err = netutils_init();
	if (err < 0)
		return err;

	err = io_state_init(&state->io, wlan, host, &AWDL_BSSID);
	if (err < 0)
		return err;

	err = get_hostname(hostname, sizeof(hostname));
	if (err < 0)
		return err;

	awdl_init_state(&state->awdl_state, hostname, &state->io.if_ether_addr, chan, clock_time_us());
	state->awdl_state.peer_cb = awdl_neighbor_add;
	state->awdl_state.peer_cb_data = (void *) &state->io;
	state->awdl_state.peer_remove_cb = awdl_neighbor_remove;
	state->awdl_state.peer_remove_cb_data = (void *) &state->io;
	/* Firmware peers for unicast (stock library behaviour). */
	station_reset(state->io.wlan_ifindex);
	bridge_reset();
	state->awdl_state.tlv_cb = engine_tlv_cb;
	awdl_service_params_value = bridge_service_params;
	ready_armed = true;
	ready_since_start = clock_time_us();
	state->awdl_state.tlv_cb_data = state;
	ieee80211_init_state(&state->ieee80211_state);

	state->next = NULL;
	state->tx_queue_multicast = circular_buf_init(16);
	state->dump = dump;

	return 0;
}

void awdl_free(struct daemon_state *state) {
	station_clear();
	circular_buf_free(state->tx_queue_multicast);
	io_state_free(&state->io);
	netutils_cleanup();
}

void awdl_stop_schedule(struct ev_loop *loop, struct daemon_state *state) {
	struct ev_state *ev = &state->ev_state;
	ev_timer_stop(loop, &ev->chan_timer);
	ev_timer_stop(loop, &ev->peer_timer);
	ev_io_stop(loop, &ev->read_wlan);
	ev_io_stop(loop, &ev->read_host);
	ev_timer_stop(loop, &ev->psf_timer);
	ev_timer_stop(loop, &goodbye_timer);
	for (int i = 0; i < MAX_GOODBYES; i++) {
		free(goodbyes[i].frame);
		goodbyes[i].frame = NULL;
	}
	ev_timer_stop(loop, &ev->mif_timer);
	ev_timer_stop(loop, &ev->tx_timer);
	ev_timer_stop(loop, &ev->tx_mcast_timer);
	ev->loop = NULL;
}

void awdl_schedule(struct ev_loop *loop, struct daemon_state *state) {

	state->ev_state.loop = loop;

	/* Timer for channel switching */
	state->ev_state.chan_timer.data = (void *) state;
	ev_timer_init(&state->ev_state.chan_timer, awdl_switch_channel, 0, 0);
	ev_timer_start(loop, &state->ev_state.chan_timer);

	/* Timer for peer table cleanup */
	state->ev_state.peer_timer.data = (void *) state;
	ev_timer_init(&state->ev_state.peer_timer, awdl_clean_peers, 0, usec_to_sec(state->awdl_state.peers.clean_interval));
	ev_timer_again(loop, &state->ev_state.peer_timer);

	/* Trigger frame reception from WLAN device */
	state->ev_state.read_wlan.data = (void *) state;
	ev_io_init(&state->ev_state.read_wlan, wlan_device_ready, state->io.wlan_fd, EV_READ);
	ev_io_start(loop, &state->ev_state.read_wlan);

	/* Trigger frame reception from host device */
	state->ev_state.read_host.data = (void *) state;
	ev_io_init(&state->ev_state.read_host, host_device_ready, state->io.host_fd, EV_READ);
	ev_io_start(loop, &state->ev_state.read_host);

	/* Timer for PSFs */
	state->ev_state.psf_timer.data = (void *) state;
	ev_timer_init(&state->ev_state.psf_timer, awdl_send_psf,
	              usec_to_sec(ieee80211_tu_to_usec(state->awdl_state.psf_interval)),
	              usec_to_sec(ieee80211_tu_to_usec(state->awdl_state.psf_interval)));
	ev_timer_start(loop, &state->ev_state.psf_timer);

	/* Timer for MIFs */
	state->ev_state.mif_timer.data = (void *) state;
	ev_timer_init(&state->ev_state.mif_timer, awdl_send_mif, 0, 0);
	ev_timer_start(loop, &state->ev_state.mif_timer);

	/* Timer for unicast packets */
	state->ev_state.tx_timer.data = (void *) state;
	ev_timer_init(&state->ev_state.tx_timer, awdl_send_unicast, 0, 0);
	ev_timer_start(loop, &state->ev_state.tx_timer);

	/* Timer for multicast packets */
	state->ev_state.tx_mcast_timer.data = (void *) state;
	ev_timer_init(&state->ev_state.tx_mcast_timer, awdl_send_multicast, 0, 0);
	ev_timer_start(loop, &state->ev_state.tx_mcast_timer);

}
