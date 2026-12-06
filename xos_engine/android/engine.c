// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * AWDL engine entry points (the role of OWL's daemon/owl.c main()).
 */
#define _GNU_SOURCE
#include "engine.h"

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>
#include <sys/system_properties.h>

#include "core.h"
#include "log.h"
#include "hopping.h"
#include "mdns_bridge.h"
#include "peers.h"
#include "tx.h"

#define WLAN_IFNAME "wonder0"
#define HOST_IFNAME "xos0"
#define LOG_TAG "XosEngine"
/* Peers listen on our channel only in some slots (macOS also serves its other
 * channels): give the withdrawal and both goodbye rounds several windows. */
#define WITHDRAW_SECONDS 1.5

extern int io_wlan_channel;
extern int io_tx_mcs;
extern int io_tx_preamble, io_tx_gi;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct daemon_state state;
static struct ev_loop *loop;
static ev_async stop_watcher;
static ev_timer withdraw_timer;
static pthread_t thread;
static bool running;
static int channel;
static char status[128];

/* OWL logs through a FILE*; forward whole lines to logcat. */
static int logcat_write(void *cookie, const char *data, int len) {
	static char line[1024];
	static size_t used;
	(void) cookie;
	for (int i = 0; i < len; i++) {
		if (data[i] == '\n' || used == sizeof(line) - 1) {
			line[used] = '\0';
			if (used)
				__android_log_write(ANDROID_LOG_INFO, LOG_TAG, line);
			used = 0;
			if (data[i] == '\n')
				continue;
		}
		line[used++] = data[i];
	}
	return len;
}

static void log_init(void) {
	static bool done;
	if (done)
		return;
	FILE *fp = funopen(NULL, NULL, logcat_write, NULL, NULL); /* bionic: no fopencookie */
	if (fp) {
		setvbuf(fp, NULL, _IOLBF, 0);
		log_set_fp(fp);
		log_set_quiet(1);
	}
	const char *level = getenv("XOS_ENGINE_LOG"); /* syslog levels, 8 = trace */
	log_set_level(level ? atoi(level) : LOG_INFO);
	done = true;
}

static void on_withdrawn(struct ev_loop *l, ev_timer *w, int revents) {
	(void) w;
	(void) revents;
	ev_break(l, EVBREAK_ALL);
}

/* Stop: peers that saw our AirDrop records first get an mDNS goodbye for them
 * (macOS otherwise keeps them until it declares the AWDL peer absent, about
 * 8 s) and action frames withdrawing them, then the loop ends. */
static void on_stop(struct ev_loop *l, ev_async *w, int revents) {
	(void) w;
	(void) revents;
	awdl_send_goodbyes(l, &state);
	if (!bridge_withdraw()) {
		ev_break(l, EVBREAK_ALL);
		return;
	}
	log_info("withdrawing AirDrop records before stop");
	ev_timer_init(&withdraw_timer, on_withdrawn, WITHDRAW_SECONDS, 0);
	ev_timer_start(l, &withdraw_timer);
}

static void *loop_thread(void *arg) {
	(void) arg;
	ev_run(loop, 0);
	return NULL;
}

int xos_engine_start(int chan_num) {
	struct awdl_chan chan;
	int err;

	pthread_mutex_lock(&lock);
	log_init();
	if (running) {
		pthread_mutex_unlock(&lock);
		return 0;
	}
	switch (chan_num) {
		case 6:
			chan = CHAN_OPCLASS_6;
			break;
		case 44:
			chan = CHAN_OPCLASS_44;
			break;
		case 149:
			chan = CHAN_OPCLASS_149;
			break;
		default:
			log_error("Unsupported channel %d (use 6, 44, or 149)", chan_num);
			pthread_mutex_unlock(&lock);
			return -EINVAL;
	}
	{
		char value[PROP_VALUE_MAX] = "";
		__system_property_get("debug.miairdrop.xos_tlvdump", value);
		core_tlv_dump = value[0] == '1';
		__system_property_get("debug.miairdrop.xos_hoplog", value);
		hopping_log = value[0] == '1';
		value[0] = '\0';
		__system_property_get("debug.miairdrop.xos_hoptest", value);
		hopping_test = atoi(value);
		value[0] = '\0';
		__system_property_get("debug.miairdrop.xos_preamble", value);
		io_tx_preamble = !strcmp(value, "he") ? 3 : 2;
		value[0] = '\0';
		__system_property_get("debug.miairdrop.xos_gi", value);
		io_tx_gi = !strcmp(value, "0.4") ? 1 : 2;
		value[0] = '\0';
		/* Default: the firmware adapts the rate (up to VHT MCS 9); a number
		 * fixes it (research). */
		io_tx_mcs = -1;
		if (__system_property_get("debug.miairdrop.xos_mcs", value) > 0 && value[0] >= '0' && value[0] <= '9') {
			io_tx_mcs = atoi(value);
			if (io_tx_mcs > (io_tx_preamble == 3 ? 11 : 9))
				io_tx_mcs = -1;
		}
		value[0] = '\0';
		core_tx_amsdu = __system_property_get("debug.miairdrop.xos_amsdu", value) > 0 ? atoi(value) : 11000;
		value[0] = '\0';
		__system_property_get("debug.miairdrop.xos_norebuild", value);
		core_no_rebuild = value[0] == '1';
		value[0] = '\0';
		__system_property_get("debug.miairdrop.xos_noqos", value);
		awdl_tx_qos = value[0] != '1';
		value[0] = '\0';
		__system_property_get("debug.miairdrop.xos_nobloom", value);
		bridge_no_bloom = value[0] == '1';
		__system_property_get("debug.miairdrop.xos_pktlog", value);
		core_pkt_log = value[0] == '1';
		core_pkt_log_reset();
		/* syslog level for this session, e.g. 7 = debug */
		if (__system_property_get("debug.miairdrop.xos_log", value) > 0)
			log_set_level(atoi(value));
	}
	log_info("start: channel %d, tx %s%s%d GI %s, %s data%s", chan_num, io_tx_preamble == 3 ? "HE" : "VHT",
	         io_tx_mcs < 0 ? " adaptive, max MCS " : " MCS ", io_tx_mcs < 0 ? 9 : io_tx_mcs, io_tx_gi == 1 ? "0.4" : "0.8", awdl_tx_qos ? "QoS" : "plain", core_tlv_dump ? " (tlv dump)" : "");
	memset(&state, 0, sizeof(state));
	io_wlan_channel = chan_num;
	err = awdl_init(&state, WLAN_IFNAME, HOST_IFNAME, chan, NULL);
	if (err < 0) {
		log_error("could not initialize core (%d)", err);
		goto out;
	}
	loop = ev_loop_new(EVFLAG_AUTO);
	if (!loop) {
		awdl_free(&state);
		err = -ENOMEM;
		goto out;
	}
	ev_async_init(&stop_watcher, on_stop);
	ev_async_start(loop, &stop_watcher);
	awdl_schedule(loop, &state);
	err = -pthread_create(&thread, NULL, loop_thread, NULL);
	if (err < 0) {
		awdl_stop_schedule(loop, &state);
		ev_loop_destroy(loop);
		loop = NULL;
		awdl_free(&state);
		goto out;
	}
	running = true;
	channel = chan_num;
out:
	pthread_mutex_unlock(&lock);
	return err;
}

int xos_engine_stop(void) {
	pthread_mutex_lock(&lock);
	if (!running) {
		pthread_mutex_unlock(&lock);
		return 0;
	}
	log_info("stop");
	ev_async_send(loop, &stop_watcher);
	pthread_join(thread, NULL);
	awdl_print_stats(&state);
	awdl_stop_schedule(loop, &state);
	ev_async_stop(loop, &stop_watcher);
	ev_timer_stop(loop, &withdraw_timer);
	ev_loop_destroy(loop);
	loop = NULL;
	awdl_free(&state);
	running = false;
	channel = 0;
	pthread_mutex_unlock(&lock);
	return 0;
}

const char *xos_engine_status(void) {
	pthread_mutex_lock(&lock);
	if (!running)
		snprintf(status, sizeof(status), "STOPPED");
	else
		snprintf(status, sizeof(status), "RUNNING channel=%d peers=%d evloop=up", channel,
		         awdl_peers_length(state.awdl_state.peers.peers));
	pthread_mutex_unlock(&lock);
	return status;
}
