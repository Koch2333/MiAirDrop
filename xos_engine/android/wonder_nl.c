// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Minimal nl80211 / rtnetlink client for the Wonder driver (no libnl).
 * Command and attribute numbers come from the Wonder consumer's
 * wonder_ven_cmd.h and the Linux UAPI headers.
 */
#include "wonder_nl.h"

#include <errno.h>
#include <net/if.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <linux/genetlink.h>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <linux/rtnetlink.h>

#include "log.h"
#include "wonder_ven_cmd.h"

#define WONDER_OUI 0x1a11
#define MSG_SIZE 4096

struct msg {
	union {
		struct nlmsghdr nlh;
		uint8_t raw[MSG_SIZE];
	};
};

static int genl_fd = -1;
static uint16_t nl80211_id;
static uint32_t seq;

static void *msg_tail(struct msg *m) {
	return m->raw + NLMSG_ALIGN(m->nlh.nlmsg_len);
}

static struct nlattr *attr_put(struct msg *m, uint16_t type, const void *data, int len) {
	struct nlattr *a = msg_tail(m);
	int total = NLA_HDRLEN + len;
	if (NLMSG_ALIGN(m->nlh.nlmsg_len) + NLA_ALIGN(total) > MSG_SIZE)
		return NULL;
	a->nla_type = type;
	a->nla_len = total;
	if (len)
		memcpy((uint8_t *) a + NLA_HDRLEN, data, len);
	memset((uint8_t *) a + total, 0, NLA_ALIGN(total) - total);
	m->nlh.nlmsg_len = NLMSG_ALIGN(m->nlh.nlmsg_len) + NLA_ALIGN(total);
	return a;
}

static void attr_u32(struct msg *m, uint16_t type, uint32_t v) { attr_put(m, type, &v, 4); }

static struct nlattr *nest_start(struct msg *m, uint16_t type) {
	return attr_put(m, type | NLA_F_NESTED, NULL, 0);
}

static void nest_end(struct msg *m, struct nlattr *nest) {
	nest->nla_len = (uint8_t *) msg_tail(m) - (uint8_t *) nest;
}

static void genl_start(struct msg *m, uint16_t family, uint8_t cmd, uint16_t flags) {
	memset(m, 0, NLMSG_HDRLEN + GENL_HDRLEN);
	m->nlh.nlmsg_len = NLMSG_HDRLEN + GENL_HDRLEN;
	m->nlh.nlmsg_type = family;
	m->nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | flags;
	m->nlh.nlmsg_seq = ++seq;
	struct genlmsghdr *g = NLMSG_DATA(&m->nlh);
	g->cmd = cmd;
	g->version = 1;
}

typedef int (*reply_cb)(struct nlmsghdr *nlh, void *arg);

/* Send @m on @fd and read replies until the ACK/DONE; returns -errno on failure. */
static int transact(int fd, struct msg *m, reply_cb cb, void *arg) {
	struct sockaddr_nl kernel = {.nl_family = AF_NETLINK};
	if (sendto(fd, m->raw, m->nlh.nlmsg_len, 0, (struct sockaddr *) &kernel, sizeof(kernel)) < 0)
		return -errno;
	uint32_t want = m->nlh.nlmsg_seq;
	uint8_t buf[16384];
	for (;;) {
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		for (struct nlmsghdr *nlh = (struct nlmsghdr *) buf; NLMSG_OK(nlh, (size_t) n);
		     nlh = NLMSG_NEXT(nlh, n)) {
			if (nlh->nlmsg_seq != want)
				continue;
			if (nlh->nlmsg_type == NLMSG_DONE)
				return 0;
			if (nlh->nlmsg_type == NLMSG_ERROR) {
				struct nlmsgerr *e = NLMSG_DATA(nlh);
				if (e->error)
					return e->error;
				/* NLM_F_REPLACE shares a bit with NLM_F_DUMP; a dump sets both. */
				if ((m->nlh.nlmsg_flags & NLM_F_DUMP) != NLM_F_DUMP)
					return 0;
				continue;
			}
			if (cb) {
				int r = cb(nlh, arg);
				if (r < 0)
					return r;
			}
		}
	}
}

static int open_netlink(int protocol) {
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, protocol);
	if (fd < 0)
		return -errno;
	struct sockaddr_nl local = {.nl_family = AF_NETLINK};
	if (bind(fd, (struct sockaddr *) &local, sizeof(local)) < 0) {
		int err = -errno;
		close(fd);
		return err;
	}
	struct timeval tv = {.tv_sec = 2};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return fd;
}

static int family_reply(struct nlmsghdr *nlh, void *arg) {
	struct genlmsghdr *g = NLMSG_DATA(nlh);
	int len = nlh->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
	for (struct nlattr *a = (struct nlattr *) ((uint8_t *) g + GENL_HDRLEN); len >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= len;
	     len -= NLA_ALIGN(a->nla_len), a = (struct nlattr *) ((uint8_t *) a + NLA_ALIGN(a->nla_len))) {
		if ((a->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_FAMILY_ID)
			*(uint16_t *) arg = *(uint16_t *) ((uint8_t *) a + NLA_HDRLEN);
	}
	return 0;
}

int wnl_init(void) {
	if (genl_fd >= 0)
		return 0;
	genl_fd = open_netlink(NETLINK_GENERIC);
	if (genl_fd < 0)
		return genl_fd;
	struct msg m;
	genl_start(&m, GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 0);
	attr_put(&m, CTRL_ATTR_FAMILY_NAME, "nl80211", sizeof("nl80211"));
	int err = transact(genl_fd, &m, family_reply, &nl80211_id);
	if (err < 0 || !nl80211_id) {
		log_error("nl80211 family not found (%d)", err);
		wnl_cleanup();
		return err < 0 ? err : -ENOENT;
	}
	return 0;
}

void wnl_cleanup(void) {
	if (genl_fd >= 0)
		close(genl_fd);
	genl_fd = -1;
	nl80211_id = 0;
}

struct phy_lookup {
	const char *name;
	int index;
};

static int phy_reply(struct nlmsghdr *nlh, void *arg) {
	struct phy_lookup *p = arg;
	int len = nlh->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
	int index = -1;
	const char *name = NULL;
	for (struct nlattr *a = (struct nlattr *) ((uint8_t *) NLMSG_DATA(nlh) + GENL_HDRLEN); len >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= len;
	     len -= NLA_ALIGN(a->nla_len), a = (struct nlattr *) ((uint8_t *) a + NLA_ALIGN(a->nla_len))) {
		void *data = (uint8_t *) a + NLA_HDRLEN;
		if (a->nla_type == NL80211_ATTR_WIPHY)
			index = *(uint32_t *) data;
		else if (a->nla_type == NL80211_ATTR_WIPHY_NAME)
			name = data;
	}
	if (name && index >= 0 && !strcmp(name, p->name))
		p->index = index;
	return 0;
}

int wnl_create_monitor(const char *phy, const char *ifname) {
	struct phy_lookup lookup = {.name = phy, .index = -1};
	struct msg m;
	genl_start(&m, nl80211_id, NL80211_CMD_GET_WIPHY, NLM_F_DUMP);
	int err = transact(genl_fd, &m, phy_reply, &lookup);
	if (err < 0 || lookup.index < 0) {
		log_error("phy '%s' not found (%d)", phy, err);
		return err < 0 ? err : -ENODEV;
	}
	genl_start(&m, nl80211_id, NL80211_CMD_NEW_INTERFACE, 0);
	attr_u32(&m, NL80211_ATTR_WIPHY, lookup.index);
	attr_put(&m, NL80211_ATTR_IFNAME, ifname, strlen(ifname) + 1);
	attr_u32(&m, NL80211_ATTR_IFTYPE, NL80211_IFTYPE_MONITOR);
	err = transact(genl_fd, &m, NULL, NULL);
	if (err < 0)
		log_error("create %s on phy%d failed (%d)", ifname, lookup.index, err);
	return err;
}

int wnl_delete_interface(const char *ifname) {
	unsigned ifindex = if_nametoindex(ifname);
	if (!ifindex)
		return 0;
	struct msg m;
	genl_start(&m, nl80211_id, NL80211_CMD_DEL_INTERFACE, 0);
	attr_u32(&m, NL80211_ATTR_IFINDEX, ifindex);
	return transact(genl_fd, &m, NULL, NULL);
}

int wnl_set_channel(int ifindex, uint32_t freq_mhz) {
	struct msg m;
	genl_start(&m, nl80211_id, NL80211_CMD_SET_CHANNEL, 0);
	attr_u32(&m, NL80211_ATTR_IFINDEX, ifindex);
	attr_u32(&m, NL80211_ATTR_WIPHY_FREQ, freq_mhz);
	attr_u32(&m, NL80211_ATTR_WIPHY_CHANNEL_TYPE, NL80211_CHAN_HT40PLUS);
	return transact(genl_fd, &m, NULL, NULL);
}

static void vendor_start(struct msg *m, int ifindex, uint32_t subcmd) {
	genl_start(m, nl80211_id, NL80211_CMD_VENDOR, 0);
	attr_u32(m, NL80211_ATTR_IFINDEX, ifindex);
	attr_u32(m, NL80211_ATTR_VENDOR_ID, WONDER_OUI);
	attr_u32(m, NL80211_ATTR_VENDOR_SUBCMD, subcmd);
}

static int vendor_send(struct msg *m, const char *what) {
	int err = transact(genl_fd, m, NULL, NULL);
	if (err < 0)
		log_error("wonder %s failed (%d)", what, err);
	return err;
}

static int mac_reply(struct nlmsghdr *nlh, void *arg) {
	int len = nlh->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
	for (struct nlattr *a = (struct nlattr *) ((uint8_t *) NLMSG_DATA(nlh) + GENL_HDRLEN); len >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= len;
	     len -= NLA_ALIGN(a->nla_len), a = (struct nlattr *) ((uint8_t *) a + NLA_ALIGN(a->nla_len))) {
		if ((a->nla_type & NLA_TYPE_MASK) != NL80211_ATTR_VENDOR_DATA)
			continue;
		int inner = a->nla_len - NLA_HDRLEN;
		for (struct nlattr *b = (struct nlattr *) ((uint8_t *) a + NLA_HDRLEN); inner >= NLA_HDRLEN && b->nla_len >= NLA_HDRLEN && b->nla_len <= inner;
		     inner -= NLA_ALIGN(b->nla_len), b = (struct nlattr *) ((uint8_t *) b + NLA_ALIGN(b->nla_len)))
			if ((b->nla_type & NLA_TYPE_MASK) == WONDER_VEN_ATTR_IF_ADDR_MAC_ADDR && b->nla_len >= NLA_HDRLEN + 6)
				memcpy(arg, (uint8_t *) b + NLA_HDRLEN, 6);
	}
	return 0;
}

int wnl_get_if_mac_addr(int ifindex, struct ether_addr *addr) {
	struct msg m;
	struct ether_addr found = {{0}};
	static const struct ether_addr zero;
	vendor_start(&m, ifindex, WONDER_VEN_SUBCMD_GET_IF_MAC_ADDR);
	int err = transact(genl_fd, &m, mac_reply, &found);
	if (err < 0)
		return err;
	if (!memcmp(&found, &zero, sizeof(zero)))
		return -ENODATA;
	*addr = found;
	return 0;
}

int wnl_set_regulatory(int ifindex, const char *country) {
	struct msg m;
	vendor_start(&m, ifindex, WONDER_VEN_SUBCMD_SET_REGULATORY);
	struct nlattr *data = attr_put(&m, NL80211_ATTR_VENDOR_DATA, NULL, 0);
	attr_put(&m, WONDER_VEN_ATTR_REG_COUNTRY_CODE, country, strlen(country) + 1);
	nest_end(&m, data);
	return vendor_send(&m, "SET_REGULATORY");
}

int wnl_set_frequency(int ifindex, uint32_t freq_mhz, uint16_t bandwidth) {
	struct msg m;
	vendor_start(&m, ifindex, WONDER_VEN_SUBCMD_SET_FREQUENCY);
	struct nlattr *data = attr_put(&m, NL80211_ATTR_VENDOR_DATA, NULL, 0);
	attr_u32(&m, WONDER_VEN_ATTR_CHANNEL_FREQ, freq_mhz);
	attr_put(&m, WONDER_VEN_ATTR_CHANNEL_BANDWIDTH, &bandwidth, 2);
	nest_end(&m, data);
	return vendor_send(&m, "SET_FREQUENCY");
}

int wnl_set_bssid_filter(int ifindex, const struct ether_addr *bssid, bool enabled) {
	struct msg m;
	uint8_t on = enabled;
	vendor_start(&m, ifindex, WONDER_VEN_SUBCMD_SET_FILTER);
	struct nlattr *data = attr_put(&m, NL80211_ATTR_VENDOR_DATA, NULL, 0);
	attr_u32(&m, WONDER_VEN_ATTR_TOP_FILTER_TYPE, WONDER_VEN_ATTR_FILTER_TYPE_BSSID);
	struct nlattr *params = nest_start(&m, WONDER_VEN_ATTR_TOP_FILTER_PARAMS);
	attr_put(&m, WONDER_VEN_ATTR_FILTER_BSSID_ENABLED, &on, 1);
	attr_put(&m, WONDER_VEN_ATTR_FILTER_BSSID_ADDR, bssid, 6);
	nest_end(&m, params);
	nest_end(&m, data);
	return vendor_send(&m, "SET_FILTER");
}

int wnl_set_fixed_tx_rate(int ifindex, uint32_t preamble, uint16_t bandwidth, uint32_t gi,
                          uint8_t nss, uint8_t mcs) {
	struct msg m;
	vendor_start(&m, ifindex, WONDER_VEN_SUBCMD_SET_FIXED_TX_RATE);
	struct nlattr *data = attr_put(&m, NL80211_ATTR_VENDOR_DATA, NULL, 0);
	attr_u32(&m, WONDER_VEN_ATTR_FIXED_TX_RATE_PREAMBLE, preamble);
	attr_put(&m, WONDER_VEN_ATTR_FIXED_TX_RATE_BW, &bandwidth, 2);
	attr_u32(&m, WONDER_VEN_ATTR_FIXED_TX_RATE_GI, gi);
	attr_put(&m, WONDER_VEN_ATTR_FIXED_TX_RATE_NSS, &nss, 1);
	attr_put(&m, WONDER_VEN_ATTR_FIXED_TX_RATE_MCS, &mcs, 1);
	nest_end(&m, data);
	return vendor_send(&m, "SET_FIXED_TX_RATE");
}

int wnl_set_feature(int ifindex, uint32_t feature, bool enable) {
	struct msg m;
	uint8_t on = enable;
	vendor_start(&m, ifindex, WONDER_VEN_SUBCMD_SET_FEATURES);
	struct nlattr *data = attr_put(&m, NL80211_ATTR_VENDOR_DATA, NULL, 0);
	attr_u32(&m, WONDER_VEN_ATTR_FEATURE_ID, feature);
	attr_put(&m, WONDER_VEN_ATTR_FEATURE_ENABLE, &on, 1);
	nest_end(&m, data);
	return vendor_send(&m, "SET_FEATURES");
}

int wnl_set_station_info(int ifindex, uint32_t action, const struct wnl_station *sta) {
	struct msg m;
	vendor_start(&m, ifindex, WONDER_VEN_SUBCMD_SET_STATION_INFO);
	struct nlattr *data = attr_put(&m, NL80211_ATTR_VENDOR_DATA, NULL, 0);
	attr_u32(&m, WONDER_VEN_ATTR_STA_INFO_ACTION, action);
	attr_put(&m, WONDER_VEN_ATTR_STA_INFO_MAC, &sta->addr, 6);
	if (action != WNL_STA_DEL) {
		attr_put(&m, WONDER_VEN_ATTR_STA_INFO_AID, &sta->aid, 2);
		attr_u32(&m, WONDER_VEN_ATTR_STA_INFO_CAPABILITY_MASK, sta->cap);
		if (sta->cap & 1)
			attr_put(&m, WONDER_VEN_ATTR_STA_INFO_HT_CAP, sta->ht, sizeof(sta->ht));
		if (sta->cap & 2)
			attr_put(&m, WONDER_VEN_ATTR_STA_INFO_VHT_CAP, sta->vht, sizeof(sta->vht));
		if ((sta->cap & 4) && sta->he_len)
			attr_put(&m, WONDER_VEN_ATTR_STA_INFO_HE_CAP, sta->he, sta->he_len);
		if (sta->cap & 8)
			attr_put(&m, WONDER_VEN_ATTR_STA_INFO_HE_6GHZ_CAP, sta->he6, sizeof(sta->he6));
	}
	nest_end(&m, data);
	return vendor_send(&m, "SET_STATION_INFO");
}

int rtnl_neighbor(int ifindex, const struct ether_addr *eth, const struct in6_addr *in6, bool add) {
	int fd = open_netlink(NETLINK_ROUTE);
	if (fd < 0)
		return fd;
	struct msg m;
	memset(&m, 0, NLMSG_HDRLEN + sizeof(struct ndmsg));
	m.nlh.nlmsg_len = NLMSG_HDRLEN + NLMSG_ALIGN(sizeof(struct ndmsg));
	m.nlh.nlmsg_type = add ? RTM_NEWNEIGH : RTM_DELNEIGH;
	m.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | (add ? NLM_F_CREATE | NLM_F_REPLACE : 0);
	m.nlh.nlmsg_seq = ++seq;
	struct ndmsg *nd = NLMSG_DATA(&m.nlh);
	nd->ndm_family = AF_INET6;
	nd->ndm_ifindex = ifindex;
	nd->ndm_state = NUD_PERMANENT;
	attr_put(&m, NDA_DST, in6, sizeof(*in6));
	if (add)
		attr_put(&m, NDA_LLADDR, eth, 6);
	int err = transact(fd, &m, NULL, NULL);
	close(fd);
	return err;
}
