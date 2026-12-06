// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Frame I/O for the Wonder driver. Based on OWL daemon/io.c
 * (Copyright (C) 2018 The Open Wireless Link Project, Milan Stute):
 * the TAP host interface is unchanged; the WLAN side creates the Wonder
 * monitor interface, configures it with Wonder vendor commands and uses a
 * raw AF_PACKET socket instead of libpcap.
 */
#include "io.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <linux/if_tun.h>

#include "hopping.h"
#include "log.h"
#include "netutils.h"
#include "wonder_nl.h"
#include "wonder_ven_cmd.h"

#define WONDER_PHY "wonder"
#define HOST_MTU 1450
#define WLAN_RCVBUF (1 << 20)

/* Set by the engine before io_state_init: AWDL channel number (6, 44 or 149). */
int io_wlan_channel = 149;
/* Starting VHT MCS (2 streams, 80 MHz) for injected frames, as the stock
 * library sets it (debug.miairdrop.xos_mcs); hardware rate adaptation is on. */
int io_tx_mcs = -1; /* < 0: firmware rate adaptation up to VHT MCS 9 */
/* Research: preamble (2 VHT, 3 HE) and guard interval (1 0.4 us, 2 0.8 us) of
 * the fixed rate: debug.miairdrop.xos_preamble / xos_gi. */
int io_tx_preamble = WONDER_VEN_ATTR_FIXED_TX_RATE_PREAMBLE_VHT;
int io_tx_gi = WONDER_VEN_ATTR_FIXED_TX_RATE_GI_0_8_US;

static int channel_freq(int channel) {
	return channel <= 14 ? 2407 + 5 * channel : 5000 + 5 * channel;
}

static int set_if_flags(const char *ifname, short set) {
	int s = socket(AF_INET6, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -errno;
	struct ifreq ifr = {0};
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
	int err = ioctl(s, SIOCGIFFLAGS, &ifr);
	if (!err) {
		ifr.ifr_flags |= set;
		err = ioctl(s, SIOCSIFFLAGS, &ifr);
	}
	err = err < 0 ? -errno : 0;
	close(s);
	return err;
}

static int configure_wonder(struct io_state *state, const struct ether_addr *bssid_filter) {
	int band_5g = io_wlan_channel > 14;
	int err = wnl_set_regulatory(state->wlan_ifindex, "CN");
	if (err < 0)
		return err;
	err = wnl_set_frequency(state->wlan_ifindex, channel_freq(io_wlan_channel),
	                        band_5g ? WONDER_VEN_ATTR_CHANNEL_BW_80 : WONDER_VEN_ATTR_CHANNEL_BW_20);
	if (err < 0)
		return err;
	err = wnl_set_bssid_filter(state->wlan_ifindex, bssid_filter, true);
	if (err < 0)
		return err;
	/* Discovery works without it; the stock library also continues. */
	if (band_5g && io_tx_mcs < 0) {
		/* Firmware rate adaptation up to VHT MCS 9, as for any Wi-Fi peer: a
		 * fixed rate either wastes airtime close by or fails at a distance.
		 * The driver needs a rate or a mask before the interface is up. */
		if (wnl_set_tx_rate_mask(state->wlan_ifindex, WONDER_VEN_ATTR_FIXED_TX_RATE_PREAMBLE_VHT,
		                         WONDER_VEN_ATTR_FIXED_TX_RATE_BW_80, 2, 9) < 0)
			log_warn("tx rate mask refused");
	} else if (band_5g && wnl_set_fixed_tx_rate(state->wlan_ifindex, io_tx_preamble,
	                                     WONDER_VEN_ATTR_FIXED_TX_RATE_BW_80, io_tx_gi, 2, io_tx_mcs) < 0)
		log_warn("continuing without fixed tx rate");
	/* Aggregation and rate adaptation, as the stock library applies them at
	 * every start: A-MPDU on, A-MSDU off, hardware rate adaptation on, channel
	 * hopping off. The fixed rate above is only the starting rate. */
	int ampdu = wnl_set_feature(state->wlan_ifindex, WONDER_FEATURE_AMPDU, true);
	int amsdu = wnl_set_feature(state->wlan_ifindex, WONDER_FEATURE_AMSDU, false);
	int ra = wnl_set_feature(state->wlan_ifindex, WONDER_FEATURE_HW_RATE_ADAPTATION, true);
	/* Channel hopping only when the Wi-Fi STA needs the radio on another
	 * channel (hopping.c); the stock library always turns it off. */
	bool hopping = hopping_wanted(state->wlan_ifindex, channel_freq(io_wlan_channel));
	err = wnl_set_feature(state->wlan_ifindex, WONDER_FEATURE_CHANNEL_HOPPING, hopping);
	if (hopping && err < 0) {
		log_warn("channel hopping refused (%d), sharing the radio without it", err);
		hopping = false;
		err = wnl_set_feature(state->wlan_ifindex, WONDER_FEATURE_CHANNEL_HOPPING, false);
	}
	if (hopping)
		hopping_enable();
	log_info("aggregation: ampdu=%d amsdu=%d ra=%d hopping=%d (%s)", ampdu, amsdu, ra, err,
	         hopping ? "on" : "off");
	if (ampdu < 0 || amsdu < 0 || ra < 0)
		return -EIO;
	return err;
}

static int open_wlan(struct io_state *state) {
	int fd = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, htons(ETH_P_ALL));
	if (fd < 0)
		return -errno;
	struct sockaddr_ll ll = {
		.sll_family = AF_PACKET,
		.sll_protocol = htons(ETH_P_ALL),
		.sll_ifindex = state->wlan_ifindex,
	};
	int one = 1, rcvbuf = WLAN_RCVBUF;
	if (bind(fd, (struct sockaddr *) &ll, sizeof(ll)) < 0) {
		int err = -errno;
		close(fd);
		return err;
	}
	/* pcap_setdirection(PCAP_D_IN) */
	if (setsockopt(fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &one, sizeof(one)) < 0)
		log_warn("wlan: cannot ignore outgoing frames (%s)", strerror(errno));
	setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &rcvbuf, sizeof(rcvbuf));
	return fd;
}

/* The host interface's IPv6 link-local address comes from this session's
 * random MAC, so duplicate address detection only delays it: while the
 * address is tentative (1-2 s) the kernel drops peers' first connections. */
static void disable_dad(const char *dev) {
	static const char *const knobs[] = {"accept_dad", "dad_transmits"};
	char path[96];
	for (unsigned i = 0; i < sizeof(knobs) / sizeof(knobs[0]); i++) {
		snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/%s", dev, knobs[i]);
		int fd = open(path, O_WRONLY | O_CLOEXEC);
		if (fd < 0 || write(fd, "0", 1) != 1)
			log_warn("tun: cannot set %s (%s)", path, strerror(errno));
		if (fd >= 0)
			close(fd);
	}
}

static int open_tun(char *dev, const struct ether_addr *self) {
	int one = 1, err, s;
	int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		log_error("tun: unable to open /dev/net/tun (%s)", strerror(errno));
		return -errno;
	}
	struct ifreq ifr = {0};
	ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
	if (*dev)
		strncpy(ifr.ifr_name, dev, IFNAMSIZ - 1);
	if (ioctl(fd, TUNSETIFF, &ifr) < 0 || ioctl(fd, FIONBIO, &one) < 0) {
		err = -errno;
		close(fd);
		return err;
	}
	strcpy(dev, ifr.ifr_name);
	disable_dad(dev);

	s = socket(AF_INET6, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	ifr.ifr_hwaddr.sa_family = 1; /* ARPHRD_ETHER */
	memcpy(ifr.ifr_hwaddr.sa_data, self, 6);
	if (ioctl(s, SIOCSIFHWADDR, &ifr) < 0) {
		log_error("tun: unable to set HW address (%s)", strerror(errno));
		goto fail;
	}
	ioctl(s, SIOCGIFFLAGS, &ifr);
	ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
	if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0) {
		log_error("tun: unable to set up (%s)", strerror(errno));
		goto fail;
	}
	ifr.ifr_mtu = HOST_MTU;
	if (ioctl(s, SIOCSIFMTU, &ifr) < 0) {
		log_error("tun: unable to set MTU (%s)", strerror(errno));
		goto fail;
	}
	close(s);
	return fd;
fail:
	err = -errno;
	close(s);
	close(fd);
	return err;
}

int io_state_init(struct io_state *state, const char *wlan, const char *host, const struct ether_addr *bssid_filter) {
	int err;
	memset(state, 0, sizeof(*state));
	state->wlan_fd = state->host_fd = -1;
	strncpy(state->wlan_ifname, wlan, IFNAMSIZ - 1);
	strncpy(state->host_ifname, host, IFNAMSIZ - 1);

	wnl_delete_interface(wlan); /* leftover from a crashed session */
	err = wnl_create_monitor(WONDER_PHY, wlan);
	if (err < 0)
		goto fail;
	state->wlan_ifindex = if_nametoindex(wlan);
	if (!state->wlan_ifindex) {
		log_error("no such interface %s", wlan);
		err = -ENODEV;
		goto fail;
	}
	err = configure_wonder(state, bssid_filter);
	if (err < 0)
		goto fail;
	err = set_if_flags(wlan, IFF_UP);
	/* The driver applied its own rate-mask ceiling (MCS 7) when the
	 * interface came up; send ours again now that it is up. */
	if (!err && io_tx_mcs < 0 && io_wlan_channel > 14 &&
	    wnl_set_tx_rate_mask(state->wlan_ifindex, WONDER_VEN_ATTR_FIXED_TX_RATE_PREAMBLE_VHT,
	                         WONDER_VEN_ATTR_FIXED_TX_RATE_BW_80, 2, 9) < 0)
		log_warn("tx rate mask refused after interface up");
	if (err < 0) {
		log_error("cannot bring up %s (%d)", wlan, err);
		goto fail;
	}
	err = link_ether_addr_get(wlan, &state->if_ether_addr);
	if (err < 0)
		goto fail;
	state->wlan_fd = open_wlan(state);
	if (state->wlan_fd < 0) {
		err = state->wlan_fd;
		log_error("wlan: cannot open %s (%d)", wlan, err);
		goto fail;
	}
	state->host_fd = open_tun(state->host_ifname, &state->if_ether_addr);
	if (state->host_fd < 0) {
		err = state->host_fd;
		goto fail;
	}
	state->host_ifindex = if_nametoindex(state->host_ifname);
	if (!state->host_ifindex) {
		err = -ENODEV;
		goto fail;
	}
	log_info("WLAN %s (%s), host %s", wlan, ether_ntoa(&state->if_ether_addr), state->host_ifname);
	return 0;
fail:
	io_state_free(state);
	return err;
}

void io_state_free(struct io_state *state) {
	if (state->host_fd >= 0)
		close(state->host_fd);
	if (state->wlan_fd >= 0)
		close(state->wlan_fd);
	state->host_fd = state->wlan_fd = -1;
	if (*state->wlan_ifname)
		wnl_delete_interface(state->wlan_ifname);
}

int wlan_recv(const struct io_state *state, uint8_t *buf, int len) {
	ssize_t n = recv(state->wlan_fd, buf, len, MSG_DONTWAIT);
	if (n < 0)
		return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -errno;
	return (int) n;
}

int wlan_send(const struct io_state *state, const uint8_t *buf, int len) {
	ssize_t n = send(state->wlan_fd, buf, len, MSG_DONTWAIT);
	if (n != len) {
		log_error("unable to inject frame (%s)", n < 0 ? strerror(errno) : "short write");
		return -1;
	}
	return 0;
}

int host_send(const struct io_state *state, const uint8_t *buf, int len) {
	if (write(state->host_fd, buf, len) < 0)
		return -1;
	return 0;
}

int host_recv(const struct io_state *state, uint8_t *buf, int *len) {
	long n = read(state->host_fd, buf, *len);
	if (n < 0) {
		if (errno != EAGAIN && errno != EWOULDBLOCK)
			log_error("tun: error reading from device (%s)", strerror(errno));
		return -1;
	}
	*len = (int) n;
	return 0;
}
