// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Linux network helpers for OWL's core. Based on OWL daemon/netutils.c
 * (Copyright (C) 2018 The Open Wireless Link Project, Milan Stute), with
 * libnl replaced by the small netlink client in wonder_nl.c.
 */
#include "netutils.h"

#include <errno.h>
#include <net/if.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "log.h"
#include "wonder_nl.h"

static int channel_to_freq(int channel) {
	if (channel <= 0)
		return 0;
	if (channel == 14)
		return 2484;
	if (channel < 14)
		return 2407 + 5 * channel;
	return 5000 + 5 * channel;
}

int netutils_init() {
	return wnl_init();
}

void netutils_cleanup() {
	wnl_cleanup();
}

int set_monitor_mode(int ifindex) {
	(void) ifindex; /* the Wonder interface is created as a monitor interface */
	return 0;
}

int is_channel_available(int ifindex, int channel, bool *is_available) {
	(void) ifindex;
	*is_available = channel_to_freq(channel) != 0;
	return 0;
}

int set_channel(int ifindex, int channel) {
	int freq = channel_to_freq(channel);
	if (!freq) {
		log_error("Invalid channel number %d", channel);
		return -EINVAL;
	}
	int err = wnl_set_channel(ifindex, freq);
	if (err < 0)
		log_warn("set channel %d failed (%d)", channel, err);
	return err;
}

static int link_updown(int ifindex, int up) {
	char ifname[IF_NAMESIZE];
	if (!if_indextoname(ifindex, ifname))
		return -errno;
	int s = socket(AF_INET6, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -errno;
	struct ifreq ifr = {0};
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
	int err = ioctl(s, SIOCGIFFLAGS, &ifr);
	if (!err) {
		if (up)
			ifr.ifr_flags |= IFF_UP;
		else
			ifr.ifr_flags &= ~IFF_UP;
		err = ioctl(s, SIOCSIFFLAGS, &ifr);
	}
	err = err < 0 ? -errno : 0;
	close(s);
	return err;
}

int link_up(int ifindex) {
	return link_updown(ifindex, 1);
}

int link_down(int ifindex) {
	return link_updown(ifindex, 0);
}

int link_ether_addr_get(const char *ifname, struct ether_addr *addr) {
	/* As the stock library: the Wonder driver picks a random MAC per session
	 * for the firmware's raw interface; the monitor interface keeps its own. */
	unsigned ifindex = if_nametoindex(ifname);
	if (ifindex && wnl_get_if_mac_addr(ifindex, addr) == 0)
		return 0;
	int s = socket(AF_INET6, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -errno;
	struct ifreq ifr = {0};
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
	int err = ioctl(s, SIOCGIFHWADDR, &ifr) < 0 ? -errno : 0;
	close(s);
	if (!err)
		memcpy(addr, ifr.ifr_hwaddr.sa_data, sizeof(*addr));
	return err;
}

int get_hostname(char *name, size_t len) {
	return gethostname(name, len) < 0 ? -errno : 0;
}

int neighbor_add(int ifindex, const struct ether_addr *eth, const struct in6_addr *in6) {
	int err = rtnl_neighbor(ifindex, eth, in6, true);
	if (err < 0)
		log_error("could not add neighbor (%d)", err);
	return err;
}

int neighbor_remove(int ifindex, const struct in6_addr *in6) {
	int err = rtnl_neighbor(ifindex, NULL, in6, false);
	if (err < 0 && err != -ENOENT)
		log_error("could not remove neighbor (%d)", err);
	return err;
}

int neighbor_add_rfc4291(int ifindex, const struct ether_addr *addr) {
	struct in6_addr in6;
	rfc4291_addr(addr, &in6);
	return neighbor_add(ifindex, addr, &in6);
}

int neighbor_remove_rfc4291(int ifindex, const struct ether_addr *addr) {
	struct in6_addr in6;
	rfc4291_addr(addr, &in6);
	return neighbor_remove(ifindex, &in6);
}

void rfc4291_addr(const struct ether_addr *eth, struct in6_addr *in6) {
	memset(in6, 0, sizeof(struct in6_addr));
	in6->s6_addr[0] = 0xfe;
	in6->s6_addr[1] = 0x80;
	in6->s6_addr[8] = eth->ether_addr_octet[0] ^ 0x02;
	in6->s6_addr[9] = eth->ether_addr_octet[1];
	in6->s6_addr[10] = eth->ether_addr_octet[2];
	in6->s6_addr[11] = 0xff;
	in6->s6_addr[12] = 0xfe;
	in6->s6_addr[13] = eth->ether_addr_octet[3];
	in6->s6_addr[14] = eth->ether_addr_octet[4];
	in6->s6_addr[15] = eth->ether_addr_octet[5];
}
