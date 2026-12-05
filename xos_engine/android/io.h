/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Frame I/O for the Wonder driver: radiotap frames on the monitor interface
 * (raw AF_PACKET socket, replacing OWL's libpcap use) and Ethernet frames on
 * the TUN/TAP host interface. Same API as OWL's daemon/io.h.
 */
#ifndef XOS_IO_H
#define XOS_IO_H

#include <limits.h>
#include <net/if.h>
#include <netinet/ether.h>
#include <stdint.h>

struct io_state {
	char wlan_ifname[IFNAMSIZ];
	int wlan_ifindex;
	char host_ifname[IFNAMSIZ];
	int host_ifindex;
	struct ether_addr if_ether_addr; /* MAC address of WLAN and host interface */
	int wlan_fd;
	int host_fd;
	int wlan_is_file; /* always 0; kept for OWL's core */
};

int io_state_init(struct io_state *state, const char *wlan, const char *host, const struct ether_addr *bssid_filter);
void io_state_free(struct io_state *state);

/* Non-blocking; returns the frame length, 0 when nothing is queued, <0 on error. */
int wlan_recv(const struct io_state *state, uint8_t *buf, int len);
int wlan_send(const struct io_state *state, const uint8_t *buf, int len);
int host_send(const struct io_state *state, const uint8_t *buf, int len);
int host_recv(const struct io_state *state, uint8_t *buf, int *len);

#endif
