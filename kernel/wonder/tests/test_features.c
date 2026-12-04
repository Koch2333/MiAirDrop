#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint32_t u32;
#define pr_err(...) ((void)0)
#define pr_debug(...) ((void)0)
#define WONDERTAP_CACHE_AMSDU_SET (1U << 5)
#define WONDERTAP_CACHE_CHANNEL_HOPPING_SET (1U << 4)
#include "feature_decls.inc"
struct wondertap_init_params { bool ampdu_enable, rate_adaptation_enable,
 amsdu_enable, channel_hopping_enable; };
struct wondertap_capability { struct { bool ampdu_aggregation, rate_adaptation,
 amsdu_aggregation, channel_hopping; } bits; };
struct wonder_data { bool channel_hopping_enable, amsdu_enable, ampdu_enable,
 rate_adaptation_enable;
 struct { unsigned cache_flags; struct wondertap_capability cap;
 struct wondertap_init_params init_params; } wondertap_data; };
struct ieee80211_hw { struct wonder_data *priv; };
struct wiphy { struct ieee80211_hw *hw; };
struct wireless_dev { int unused; };
struct nlattr { const void *value; unsigned length; };
static struct nlattr values[3];
static const int wonder_set_features_policy[3];
static int malformed, omit;
static struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *w) { return w->hw; }
static int nla_parse(struct nlattr **tb, int max, const void *data, int len,
 const void *policy, void *ext)
{
 (void)data; (void)len; (void)ext;
 assert(max == 2 && policy == wonder_set_features_policy);
 if (malformed) return -EINVAL;
 for (int i = 0; i <= max; i++) tb[i] = i && i != omit ? &values[i] : NULL;
 return 0;
}
static u32 nla_get_u32(struct nlattr *a) { u32 v; assert(a->length == 4); memcpy(&v,a->value,4); return v; }
static u8 nla_get_u8(struct nlattr *a) { assert(a->length == 1); return *(const u8 *)a->value; }
#include "feature_functions.inc"
static unsigned requested(const struct wonder_data *w)
{
 return w->channel_hopping_enable | (w->amsdu_enable << 1) |
 (w->ampdu_enable << 2) | (w->rate_adaptation_enable << 3);
}
int main(void)
{
 struct wonder_data w = {0};
 struct ieee80211_hw hw = {.priv=&w}; struct wiphy phy = {.hw=&hw};
 u32 id; u8 enable;
 values[1] = (struct nlattr){&id,4}; values[2] = (struct nlattr){&enable,1};
 for (id=0; id<4; id++) for (unsigned v=0; v<256; v++) {
  memset(&w,0,sizeof(w)); enable=v;
  assert(!wonder_vendor_cmd_set_features(&phy,NULL,NULL,0));
  assert(requested(&w) == (v ? 1U << id : 0));
 }
 for (unsigned caps=0; caps<16; caps++) for (unsigned req=0; req<16; req++) {
  memset(&w,0,sizeof(w));
  w.wondertap_data.cap.bits.channel_hopping = !!(caps&1);
  w.wondertap_data.cap.bits.amsdu_aggregation = !!(caps&2);
  w.wondertap_data.cap.bits.ampdu_aggregation = !!(caps&4);
  w.wondertap_data.cap.bits.rate_adaptation = !!(caps&8);
  for (id=0; id<4; id++) {
   enable=!!(req&(1U<<id));
   assert(!wonder_vendor_cmd_set_features(&phy,NULL,NULL,0));
  }
  wonder_prepare_features(&w);
  unsigned expected=caps&req;
  assert(requested(&w)==expected);
  const struct wondertap_init_params *p=&w.wondertap_data.init_params;
  assert((p->channel_hopping_enable | (p->amsdu_enable<<1) |
   (p->ampdu_enable<<2) | (p->rate_adaptation_enable<<3))==expected);
 }
 struct wonder_data before=w;
 const u32 unknown[]={4,255,0x80000000U,0xffffffffU};
 for (unsigned i=0;i<sizeof(unknown)/sizeof(*unknown);i++) {
  id=unknown[i]; assert(wonder_vendor_cmd_set_features(&phy,NULL,NULL,0)==-EINVAL);
  assert(!memcmp(&w,&before,sizeof(w)));
 }
 id=2;
 for (omit=1;omit<=2;omit++) {
  assert(wonder_vendor_cmd_set_features(&phy,NULL,NULL,0)==-EINVAL);
  assert(!memcmp(&w,&before,sizeof(w)));
 }
 omit=0; malformed=1;
 assert(wonder_vendor_cmd_set_features(&phy,NULL,NULL,0)==-EINVAL);
 assert(!memcmp(&w,&before,sizeof(w)));
 puts("PASS: actual Xiaomi feature callback and startup clamp; 1024 enable/ID and 256 request/capability cases; unknown/missing/malformed attrs preserve state");
}
