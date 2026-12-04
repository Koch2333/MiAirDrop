#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "xiaomi_contract.h"
#define READ_ONCE(v) (v)
#define pr_err(...) ((void)0)
#define pr_debug(...) ((void)0)
#define PDEV_NAME "wondertap0"
#define VDEV_NAME "wonder0"
#define WONDERTAP_CACHE_AMSDU_SET 1
#define WONDERTAP_CACHE_CHANNEL_HOPPING_SET 2
struct net_device { int max_mtu,refs;bool rx; };
struct wondertap_init_params { bool ampdu_enable,rate_adaptation_enable,amsdu_enable,channel_hopping_enable; };
struct wondertap_capability { unsigned version,raw_bits;struct {bool ampdu_aggregation,rate_adaptation,amsdu_aggregation,channel_hopping;}bits; };
struct wondertap_data { struct wondertap_init_params init_params;struct wondertap_capability cap;unsigned cache_flags; };
struct wonder_data { bool provider_ready,rx_handler_registered,amsdu_enable,channel_hopping_enable,ampdu_enable,rate_adaptation_enable;
 struct net_device *pdev,*vdev;struct wondertap_data wondertap_data; };
struct ieee80211_hw {struct wonder_data *priv;};
static struct net_device physical={.max_mtu=1500},monitor={.max_mtu=1500};
static int init_net;
static const char *physical_name=PDEV_NAME;
static int failure,init_calls,deinit_calls,register_calls,unregister_calls,live;
static struct net_device *dev_get_by_name(int *net,const char *name)
{
 assert(net==&init_net);
 bool p=!strcmp(name,PDEV_NAME);assert(p||!strcmp(name,VDEV_NAME));
 if(failure==(p?3:4))return NULL;
 struct net_device *d=p?&physical:&monitor;d->refs++;return d;
}
static void dev_put(struct net_device *d) { assert(d->refs==1);d->refs--; }
static int dev_set_mtu(struct net_device *d,int mtu) { assert(d==&monitor&&mtu==1500);return failure==5?-EINVAL:0; }
static void wonder_rx_handler(void) {}
static int netdev_rx_handler_register(struct net_device *d,void(*fn)(void),struct wonder_data *w)
{ assert(d==&physical&&fn==wonder_rx_handler&&w->vdev==&monitor&&!d->rx);register_calls++;if(failure==6)return -EBUSY;d->rx=true;return 0; }
static void netdev_rx_handler_unregister(struct net_device *d)
{ assert(d==&physical&&d->rx);d->rx=false;unregister_calls++; }
static int wondertap_get_capabilities(struct wondertap_data *d,struct wondertap_capability *cap)
{ assert(cap==&d->cap);return failure==1?-ERANGE:0; }
static int wondertap_init(struct wondertap_data *d,const struct wondertap_init_params *p)
{ assert(p==&d->init_params&&!live);init_calls++;if(failure==2)return -EIO;live=1;return 0; }
static void wondertap_deinit(struct wondertap_data *d)
{ (void)d;assert(live&&!physical.refs&&!monitor.refs&&!physical.rx);live=0;deinit_calls++; }
#include "start_functions.inc"
int main(void)
{
 for(int fail=0;fail<7;fail++) {
  failure=fail;init_calls=deinit_calls=register_calls=unregister_calls=0;
  struct wonder_data w={.provider_ready=true};struct ieee80211_hw hw={.priv=&w};
  int r=wonder_start(&hw);
  bool success=!fail;
  assert((r==0)==success);
  if(success) {
   assert(physical.refs==1&&monitor.refs==1&&live);
   assert(register_calls==1&&w.rx_handler_registered);
   wonder_stop(&hw,false);
  }
  assert(!physical.refs&&!monitor.refs&&!live&&!physical.rx);
  assert(deinit_calls==(fail!=1&&fail!=2));
  assert(unregister_calls==success);
 }
 failure=0;
 struct wonder_data w={0};struct ieee80211_hw hw={.priv=&w};
 assert(wonder_start(&hw)==-ENODEV&&!physical.refs&&!monitor.refs);
 puts("PASS: actual start/stop, capability/init/pdev/vdev/MTU/RX failure unwind, held references released before vendor teardown");
}
