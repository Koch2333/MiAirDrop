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

/* RTM_NEWNEIGH / RTM_DELNEIGH, permanent IPv6 neighbor entries. */
int rtnl_neighbor(int ifindex, const struct ether_addr *eth, const struct in6_addr *in6, bool add);

#endif
