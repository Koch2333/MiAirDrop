/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Minimal nl80211 / rtnetlink client for the Wonder driver (no libnl).
 */
#ifndef XOS_WONDER_NL_H
#define XOS_WONDER_NL_H

#include <stdbool.h>
#include <stdint.h>
#include <netinet/in.h>
#include <netinet/ether.h>

int wnl_init(void);
void wnl_cleanup(void);

/* NL80211_CMD_NEW_INTERFACE of type monitor on the phy called @phy. */
int wnl_create_monitor(const char *phy, const char *ifname);
/* NL80211_CMD_DEL_INTERFACE; succeeds when the interface is already gone. */
int wnl_delete_interface(const char *ifname);

/* NL80211_CMD_SET_CHANNEL (HT40+), as OWL does. */
int wnl_set_channel(int ifindex, uint32_t freq_mhz);

/* Wonder vendor commands (NL80211_CMD_VENDOR, OUI 0x1a11). */
int wnl_set_regulatory(int ifindex, const char *country);
/* The session MAC the firmware uses for the raw interface (random per session). */
int wnl_get_if_mac_addr(int ifindex, struct ether_addr *addr);
int wnl_set_frequency(int ifindex, uint32_t freq_mhz, uint16_t bandwidth);
int wnl_set_bssid_filter(int ifindex, const struct ether_addr *bssid, bool enabled);
int wnl_set_tx_rate_mask(int ifindex, uint32_t preamble, uint16_t bandwidth, uint8_t nss, uint8_t mcs);
int wnl_set_fixed_tx_rate(int ifindex, uint32_t preamble, uint16_t bandwidth, uint32_t gi,
                          uint8_t nss, uint8_t mcs);

/* SET_FEATURES: @feature is enum wonder_feature (hopping, A-MSDU, A-MPDU, RA). */
int wnl_set_feature(int ifindex, uint32_t feature, bool enable);

/* SET_STATION_INFO: @action is the wire value (1 NEW, 2 UPDATE, 3 DEL). For DEL
 * only the MAC is sent. @cap: bit0 HT, bit1 VHT, bit2 HE, bit3 HE 6 GHz. */
#define WNL_STA_NEW 1
#define WNL_STA_UPDATE 2
#define WNL_STA_DEL 3

struct wnl_station {
	struct ether_addr addr;
	uint16_t aid;
	uint32_t cap;
	uint8_t ht[26];
	uint8_t vht[12];
	uint8_t he[17];
	uint8_t he_len;
	uint8_t he6[2];
};
int wnl_set_station_info(int ifindex, uint32_t action, const struct wnl_station *sta);

/* Operating frequency (MHz) of a connected interface, e.g. the Wi-Fi STA; 0 if none. */
uint32_t wnl_get_iface_freq(int ifindex);

/* GET_MAC_TSF: the firmware TSF (us) and the CLOCK_MONOTONIC time (ns) it was read at. */
int wnl_get_mac_tsf(int ifindex, uint32_t *tsf, uint64_t *mono_ns);

/* SET_CHANNEL_SCHEDULE_REQ: the firmware visits @list (one entry per @dwell_tu)
 * cyclically, starting with entry @next_index at TSF @switch_tsf. @role: 0 the
 * raw (AWDL) channel, 1 the Wi-Fi STA's channel. @bandwidth: 0 20, 1 40, 2 80 MHz. */
#define WNL_ROLE_RAW 0
#define WNL_ROLE_STA 1
struct wnl_schedule_entry {
	uint32_t freq;
	uint32_t bandwidth;
	uint32_t role;
};
int wnl_set_channel_schedule(int ifindex, const struct wnl_schedule_entry *list, uint8_t count,
                             uint32_t next_index, uint32_t dwell_tu, uint32_t switch_tsf);

/* GET_CHANNEL_STATUS_REPORT as text (research aid). */
int wnl_get_channel_status(int ifindex, char *out, int room);

/* RTM_NEWNEIGH / RTM_DELNEIGH, permanent IPv6 neighbor entries. */
int rtnl_neighbor(int ifindex, const struct ether_addr *eth, const struct in6_addr *in6, bool add);

#endif
