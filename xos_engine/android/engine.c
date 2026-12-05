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

#include "core.h"
#include "log.h"
#include "peers.h"

#define WLAN_IFNAME "wonder0"
#define HOST_IFNAME "xos0"
#define LOG_TAG "XosEngine"

extern int io_wlan_channel;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct daemon_state state;
static struct ev_loop *loop;
static ev_async stop_watcher;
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

static void on_stop(struct ev_loop *l, ev_async *w, int revents) {
	(void) w;
	(void) revents;
	ev_break(l, EVBREAK_ALL);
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
	log_info("start: channel %d", chan_num);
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
