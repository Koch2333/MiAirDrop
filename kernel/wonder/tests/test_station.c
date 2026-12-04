/* SPDX-License-Identifier: GPL-2.0-only */
/* Shims surround the actual extracted station command/work functions. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define ETH_ALEN 6
#define BIT(x) (1U << (x))
#define GFP_ATOMIC 0
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
struct ieee80211_mcs_info { u8 bytes[16]; };
struct ieee80211_vht_mcs_info { u8 bytes[8]; };
struct ieee80211_ht_cap {
 u16 cap_info; u8 ampdu_params_info; struct ieee80211_mcs_info mcs; u8 rest[7];
} __attribute__((packed));
struct ieee80211_vht_cap { u32 vht_cap_info; struct ieee80211_vht_mcs_info supp_mcs; } __attribute__((packed));
struct ieee80211_he_cap_elem { u8 bytes[17]; };
struct ieee80211_he_6ghz_capa { u16 capa; } __attribute__((packed));
#include "station_abi.inc"
struct work_struct { void (*fn)(struct work_struct *); };
#define INIT_WORK(w, f) ((w)->fn = (f))
struct wondertap_data { int unused; };
struct wonder_data { struct wondertap_data wondertap_data; void *workqueue; };
struct ieee80211_hw { struct wonder_data *priv; };
struct wiphy { struct ieee80211_hw *hw; };
struct wireless_dev { int unused; };
struct ieee80211_vif { int unused; };
struct ieee80211_sta;
struct ieee80211_link_sta {
 struct ieee80211_sta *sta;
 struct { bool ht_supported; u16 cap; struct ieee80211_mcs_info mcs; } ht_cap;
 struct { bool vht_supported; u32 cap; struct ieee80211_vht_mcs_info vht_mcs; } vht_cap;
 struct { bool has_he; struct ieee80211_he_cap_elem he_cap_elem; } he_cap;
};
struct ieee80211_sta { u16 aid; u8 addr[6]; struct ieee80211_link_sta deflink; };
#include "station_work.inc"
struct nlattr { size_t size; u8 bytes[32]; };
static struct nlattr attrs[WONDER_VEN_ATTR_STA_INFO_MAX + 1];
static bool present[WONDER_VEN_ATTR_STA_INFO_MAX + 1];
static int wonder_set_station_info_policy[1], parse_error;
static int provider_result, provider_calls, error_logs, allocations, allocation_fails;
static struct wondertap_station_info received;
static enum wondertap_station_action received_action;
static struct work_struct *queued;
#define pr_err(...) ((void)error_logs++)
#define pr_debug(...) ((void)0)
static struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *p) { return p->hw; }
static int nla_parse(struct nlattr **tb, int max, const void *data, int len, void *policy, void *ack)
{
 (void)data; (void)len; (void)policy; (void)ack;
 for (int i = 0; i <= max; i++) tb[i] = present[i] ? &attrs[i] : NULL;
 return parse_error;
}
static size_t nla_len(const struct nlattr *n) { return n->size; }
static void *nla_data(struct nlattr *n) { return n->bytes; }
static u32 nla_get_u32(struct nlattr *n) { u32 v; memcpy(&v, n->bytes, 4); return v; }
static u16 nla_get_u16(struct nlattr *n) { u16 v; memcpy(&v, n->bytes, 2); return v; }
static void nla_memcpy(void *p, struct nlattr *n, size_t size) { memcpy(p, n->bytes, size); }
static void *kzalloc(size_t size, int flags)
{ (void)flags; if (allocation_fails) return NULL; allocations++; return calloc(1, size); }
static void kfree(void *p) { assert(p && allocations > 0); allocations--; free(p); }
static bool queue_work(void *queue, struct work_struct *work)
{ assert(queue && !queued); queued = work; return true; }
static int wondertap_set_station_info(struct wondertap_data *data,
 enum wondertap_station_action action, struct wondertap_station_info *info)
{ assert(data); received = *info; received_action = action; provider_calls++; return provider_result; }
#include "station_functions.inc"

int main(void)
{
 struct wonder_data wd = { .workqueue = (void *)1 };
 struct ieee80211_hw hw = { &wd };
 struct wiphy phy = { &hw };
 struct ieee80211_sta sta = { .aid = 31, .addr = { 2, 1, 2, 3, 4, 5 } };
 const int outcomes[] = { 0, -ENODEV, -EOPNOTSUPP, -EBUSY, -ETIMEDOUT, -EIO };
 sta.deflink.sta = &sta;
 present[WONDER_VEN_ATTR_STA_INFO_ACTION] = present[WONDER_VEN_ATTR_STA_INFO_MAC] = true;
 attrs[WONDER_VEN_ATTR_STA_INFO_ACTION].size = 4;
 attrs[WONDER_VEN_ATTR_STA_INFO_MAC].size = 6;
 memcpy(attrs[WONDER_VEN_ATTR_STA_INFO_MAC].bytes, sta.addr, 6);
 /* Xiaomi: vendor actions are 1-based; XOS always sees success. */
 for (unsigned int action = 1; action <= 4; action++) {
  memcpy(attrs[WONDER_VEN_ATTR_STA_INFO_ACTION].bytes, &action, 4);
  for (unsigned int i = 0; i < sizeof(outcomes)/sizeof(outcomes[0]); i++) {
   provider_result = outcomes[i];
   assert(wonder_vendor_cmd_set_station_info(&phy, NULL, NULL, 0) == 0);
   assert(received_action == action - 1 && !memcmp(received.mac, sta.addr, 6));
  }
 }
 int calls = provider_calls;
 for (unsigned int action = 0; action <= 5; action += 5) {
  memcpy(attrs[WONDER_VEN_ATTR_STA_INFO_ACTION].bytes, &action, 4);
  assert(wonder_vendor_cmd_set_station_info(&phy, NULL, NULL, 0) == -EINVAL);
 }
 assert(provider_calls == calls);
 { unsigned int one = 1; memcpy(attrs[WONDER_VEN_ATTR_STA_INFO_ACTION].bytes, &one, 4); }
 attrs[WONDER_VEN_ATTR_STA_INFO_MAC].size = 5;
 assert(wonder_vendor_cmd_set_station_info(&phy, NULL, NULL, 0) == -EINVAL);
 attrs[WONDER_VEN_ATTR_STA_INFO_MAC].size = 6;
 present[WONDER_VEN_ATTR_STA_INFO_ACTION] = false;
 assert(wonder_vendor_cmd_set_station_info(&phy, NULL, NULL, 0) == -EINVAL);
 assert(provider_calls == calls);
 allocation_fails = 1;
 assert(wonder_sta_add(&hw, NULL, &sta) == -ENOMEM);
 assert(wonder_sta_remove(&hw, NULL, &sta) == -ENOMEM);
 assert(!allocations && !queued);
 allocation_fails = 0;
 provider_result = -EBUSY;
 sta.deflink.ht_cap.ht_supported = sta.deflink.vht_cap.vht_supported = sta.deflink.he_cap.has_he = true;
 assert(!wonder_sta_add(&hw, NULL, &sta));
 assert(allocations == 1 && queued);
 int logs = error_logs;
 struct work_struct *work = queued; queued = NULL; work->fn(work);
 assert(!allocations && error_logs == logs + 1);
 assert(received_action == WONDERTAP_STATION_STATE_NEW && received.aid == 31);
 assert(received.capability_mask == 7 && received.he_capa_len == 17);
 provider_result = 0;
 assert(!wonder_sta_remove(&hw, NULL, &sta));
 work = queued; queued = NULL; work->fn(work);
 assert(!allocations && error_logs == logs + 1 && received_action == WONDERTAP_STATION_STATE_DEL);
 puts("Consumer station PASS: 1-based vendor actions, 24 provider outcomes report success, invalid actions rejected, allocation errors return, worker failures log and free");
 return 0;
}
