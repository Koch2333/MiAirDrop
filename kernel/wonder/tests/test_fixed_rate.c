#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define pr_err(...) ((void)0)
#define pr_warn(...) ((void)0)
#define pr_debug(...) ((void)0)
#include "rate_decls.inc"
struct nlattr { unsigned length; void *value; };
struct wonder_data { int wondertap_data; };
struct ieee80211_hw { struct wonder_data *priv; };
struct wiphy { struct ieee80211_hw *hw; };
struct wireless_dev { int unused; };
static const int wonder_fixed_rate_policy[6];
static struct nlattr values[6];
static unsigned omit, wrong_length, calls;
static int provider_error;
static struct wondertap_fixed_tx_rate_params observed;
static struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *w) { return w->hw; }
static int nla_parse(struct nlattr **tb,int max,const void *data,int bytes,const void *policy,void *ext)
{
 (void)data;(void)bytes;(void)ext;assert(max==5&&policy==wonder_fixed_rate_policy);
 if(wrong_length)return -EINVAL;
 for(int i=0;i<=5;i++)tb[i]=i&&i!=omit?&values[i]:NULL;
 return 0;
}
static u32 nla_get_u32(struct nlattr *a) { u32 n;assert(a->length==4);memcpy(&n,a->value,4);return n; }
static u16 nla_get_u16(struct nlattr *a) { u16 n;assert(a->length==2);memcpy(&n,a->value,2);return n; }
static u8 nla_get_u8(struct nlattr *a) { assert(a->length==1);return *(u8 *)a->value; }
static int wondertap_set_fixed_tx_rate(int *state,const struct wondertap_fixed_tx_rate_params *p)
{ (void)state;calls++;observed=*p;return provider_error; }
#include "rate_functions.inc"
int main(void)
{
 struct wonder_data w={0};struct ieee80211_hw hw={.priv=&w};struct wiphy phy={.hw=&hw};
 u32 preamble=1,gi=0;u8 nss=1,mcs=0;u16 *width=malloc(2);assert(width);
 values[1]=(struct nlattr){4,&preamble};values[2]=(struct nlattr){2,width};
 values[3]=(struct nlattr){4,&gi};values[4]=(struct nlattr){1,&nss};values[5]=(struct nlattr){1,&mcs};
 for(preamble=1;preamble<=2;preamble++)for(unsigned bw=0;bw<65536;bw++) {
  *width=bw;unsigned before=calls;
  bool valid=bw<=(preamble==1?1:3);
  assert(wonder_vendor_cmd_set_fixed_tx_rate(&phy,NULL,NULL,0)==(valid?0:-EINVAL));
  assert(calls==before+valid);
  if(valid)assert(observed.bw==bw&&observed.preamble==preamble&&observed.nss==1&&observed.mcs==0&&observed.gi==0);
 }
 preamble=1;*width=0;
 for(omit=1;omit<=5;omit++)assert(wonder_vendor_cmd_set_fixed_tx_rate(&phy,NULL,NULL,0)==-EINVAL);
 omit=0;wrong_length=1;assert(wonder_vendor_cmd_set_fixed_tx_rate(&phy,NULL,NULL,0)==-EINVAL);wrong_length=0;
 provider_error=-EBUSY;assert(wonder_vendor_cmd_set_fixed_tx_rate(&phy,NULL,NULL,0)==-EBUSY);
 free(width);
 puts("PASS: actual fixed-rate vendor callback, 131072 width/preamble cases, exact two-byte allocation, missing/invalid attrs and provider errors");
}
