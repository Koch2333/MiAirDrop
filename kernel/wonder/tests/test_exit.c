#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define pr_debug(...) ((void)0)
struct net_device { bool rx; int refs; };
struct ieee80211_hw { bool registered; };
struct wonder_data {
 bool provider_ready, rx_handler_registered;
 struct ieee80211_hw *hw;
 struct net_device *vdev, *pdev;
 void *workqueue;
 int tx_work;
};
static struct wonder_data *instance;
static int stage, cancel_count, rx_count;
static bool rtnl, queued_station_work;
static void wonder_ssr_exit(struct wonder_data *w)
{ assert(w==instance && !w->provider_ready && stage==0); stage=1; }
static void ieee80211_stop_queues(struct ieee80211_hw *hw)
{ assert(hw==instance->hw && stage==1); stage=2; }
static void rtnl_lock(void) { assert(!rtnl && stage==2); rtnl=true; }
static void netdev_rx_handler_unregister(struct net_device *pdev)
{ assert(rtnl && stage==2 && pdev==instance->pdev && pdev->rx); pdev->rx=false; rx_count++; }
static void dev_put(struct net_device *dev)
{ assert(rtnl && stage==2 && dev==instance->vdev && dev->refs==1); dev->refs--; }
static void rtnl_unlock(void)
{ assert(rtnl && stage==2 && (!instance->pdev || !instance->pdev->rx)); rtnl=false; stage=3; }
static void cancel_delayed_work_sync(int *work)
{
 assert(work==&instance->tx_work);
 if (!cancel_count) { assert(stage==3); stage=4; }
 else { assert(stage==5); stage=6; }
 cancel_count++;
}
static void ieee80211_unregister_hw(struct ieee80211_hw *hw)
{
 assert(!rtnl && stage==4 && hw->registered);
 assert(!instance->vdev && (!instance->pdev || !instance->pdev->rx));
 hw->registered=false; queued_station_work=true; stage=5;
}
static void flush_workqueue(void *queue)
{ assert(queue==instance->workqueue && stage==6); queued_station_work=false; stage=7; }
static void destroy_workqueue(void *queue)
{ assert(queue==instance->workqueue && stage==7 && !queued_station_work); free(queue); stage=8; }
static void ieee80211_free_hw(struct ieee80211_hw *hw)
{ assert(stage==8 && !hw->registered && !queued_station_work); free(hw); free(instance); instance=NULL; stage=9; }
#include "exit_functions.inc"

int main(void)
{
 for (int active=0;active<3;active++) {
  stage=cancel_count=rx_count=0;
  struct net_device pdev={.rx=active==2},vdev={.refs=active!=0};
  instance=calloc(1,sizeof(*instance)); assert(instance);
  instance->hw=calloc(1,sizeof(*instance->hw)); assert(instance->hw);
  instance->hw->registered=true; instance->provider_ready=true;
  instance->workqueue=calloc(1,1); assert(instance->workqueue);
  if (active) { instance->pdev=&pdev; instance->vdev=&vdev; }
  instance->rx_handler_registered=active==2;
  wonder_mac80211_exit(instance);
  assert(stage==9 && cancel_count==2 && rx_count==(active==2) && vdev.refs==0);
 }
 wonder_mac80211_exit(NULL);
 assert(stage==9);
 puts("PASS: actual mac80211 exit functions detach RX before unregister, drain delayed/station work before free, handle inactive/null instances");
}
