/* Actual consumer functions with deliberately moving skb heads and ownership checks. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xiaomi_contract.h"
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint16_t __le16;
typedef int rx_handler_result_t;
#define RX_HANDLER_CONSUMED 1
#define READ_ONCE(v) (v)
#define unlikely(v) (v)
#define IS_ENABLED(v) 0
#define pr_err(...) ((void)0)
#define pr_info_once(...) ((void)0)
#define print_hex_dump(...) ((void)0)
#define le16_to_cpu(v) (v)
#define cpu_to_le16(v) (v)
#define GFP_ATOMIC 0
#define ETH_ALEN 6
#define IEEE80211_FCTL_VERS 3
#define IEEE80211_FCTL_FTYPE 12
#define NL80211_IFTYPE_ADHOC 1
#define WONDER_DATA_80211_RADIOTAP 0
#define WONDER_DATA_80211 1
struct ieee80211_radiotap_header { u8 it_version, it_pad; u16 it_len; uint32_t it_present; };
struct ieee80211_hdr { u16 frame_control, duration; u8 addr1[6],addr2[6],addr3[6]; u16 seq; } __attribute__((packed));
struct wonder_txd { bool is_unicast; u8 frame_type, tid, reserved; };
#define WONDER_TX_ROOM (sizeof(struct ieee80211_radiotap_header)+1+sizeof(struct wonder_txd))
struct net_device {
 bool running, present;
 struct { unsigned rx_length_errors, rx_dropped, rx_packets, rx_bytes;
 unsigned tx_errors, tx_packets, tx_bytes; } stats;
 unsigned rx_consumed, tx_consumed, rx_drops, tx_drops;
};
struct ieee80211_bss_conf { u8 bssid[6]; };
struct ieee80211_vif { struct ieee80211_bss_conf bss_conf; };
struct wonder_data { bool provider_ready; struct net_device *pdev,*vdev;
 int data_version,iftype; struct ieee80211_vif *vif; };
struct ieee80211_hw { struct wonder_data *priv; };
struct ieee80211_tx_control { int unused; };
struct sk_buff { u8 *base,*data; size_t capacity,len,linear; struct net_device *dev; bool original; };
static unsigned allocated,freed,original_freed,tx_queued,rx_queued,moves;
static bool copy_fail,force_move;
static int queue_result;
static u8 observed[512],original_image[512],observed_txd[4];
static size_t observed_len,original_len;
static bool ieee80211_is_mgmt(u16 fc) { return (fc&12)==0; }
static bool ieee80211_is_data(u16 fc) { return (fc&12)==8; }
static bool ieee80211_is_ctl(u16 fc) { return (fc&12)==4; }
static bool ieee80211_is_action(u16 fc) { return (fc&0xfc)==0xd0; }
static bool ieee80211_is_probe_req(u16 fc) { return (fc&0xfc)==0x40; }
static bool ieee80211_is_data_qos(u16 fc) { return (fc&0x8c)==0x88; }
static unsigned ieee80211_hdrlen(u16 fc)
{ return ieee80211_is_data(fc) ? 24+((fc&0x300)==0x300?6:0)+(ieee80211_is_data_qos(fc)?2:0)+((ieee80211_is_data_qos(fc)&&(fc&0x8000))?4:0) : ieee80211_is_mgmt(fc)?24:10; }
static unsigned ieee80211_get_tid(struct ieee80211_hdr *h)
{ return ((u8 *)h)[24+((h->frame_control&0x300)==0x300?6:0)]&15; }
static bool is_multicast_ether_addr(const u8 *p) { return p[0]&1; }
static bool netif_running(struct net_device *d) { return d->running; }
static bool netif_device_present(struct net_device *d) { return d->present; }
static struct sk_buff *packet(const void *p,size_t n,size_t head,bool original)
{
 struct sk_buff *s=calloc(1,sizeof(*s)); assert(s);
 s->capacity=head+n+1; s->base=malloc(s->capacity); assert(s->base);
 memset(s->base,0xa5,s->capacity); s->data=s->base+head; s->len=n;
 s->linear=force_move?0:n; s->original=original; if(n)memcpy(s->data,p,n);
 allocated++; return s;
}
static void dispose(struct sk_buff *s) { assert(s && s->base); free(s->base); free(s); freed++; }
static bool pskb_may_pull(struct sk_buff *s,size_t n)
{
 if(n>s->len)return false;
 if(n>s->linear) {
  size_t head=s->data-s->base; u8 *next=malloc(s->capacity); assert(next);
  memcpy(next,s->base,s->capacity); free(s->base); s->base=next;s->data=next+head;s->linear=n;moves++;
 }
 return true;
}
static struct sk_buff *skb_copy_expand(struct sk_buff *s,size_t head,size_t tail,int gfp)
{ (void)tail;(void)gfp; return copy_fail?NULL:packet(s->data,s->len,head,false); }
static void *skb_push(struct sk_buff *s,size_t n)
{ assert((size_t)(s->data-s->base)>=n);s->data-=n;s->len+=n;return s->data; }
static void *skb_pull(struct sk_buff *s,size_t n)
{ assert(s->len>=n);s->data+=n;s->len-=n;return s->data; }
static void ieee80211_free_txskb(struct ieee80211_hw *hw,struct sk_buff *s)
{ (void)hw;assert(s->original && s->len==original_len && !memcmp(s->data,original_image,original_len));original_freed++;dispose(s); }
static void kfree_skb(struct sk_buff *s) { assert(!s->original);dispose(s); }
static void dev_core_stats_rx_dropped_inc(struct net_device *d) { d->rx_drops++; }
static void dev_core_stats_tx_dropped_inc(struct net_device *d) { d->tx_drops++; }
static void dev_sw_netstats_rx_add(struct net_device *d,size_t n) { (void)d;(void)n; }
static void dev_sw_netstats_tx_add(struct net_device *d,int count,size_t n) { (void)d;(void)count;(void)n; }
static int net_xmit_eval(int r) { return r==2?0:r; }
static int dev_queue_xmit(struct sk_buff *s)
{
 assert(!s->original && s->dev && s->len<=sizeof(observed));
 assert((size_t)(s->data-s->base)>=4);memcpy(observed_txd,s->data-4,4);
 memcpy(observed,s->data,s->len);observed_len=s->len;tx_queued++;s->dev->tx_consumed++;dispose(s);
 return queue_result;
}
static void netif_receive_skb(struct sk_buff *s)
{ assert(!s->original && s->dev);rx_queued++;s->dev->rx_consumed++;dispose(s); }
#include "monitor_io_functions.inc"
static void tx(struct ieee80211_hw *hw,const void *p,size_t n)
{
 unsigned before=original_freed;
 memcpy(original_image,p,n);original_len=n;
 struct sk_buff *s=packet(p,n,0,true);
 wonder_tx(hw,NULL,s);assert(original_freed==before+1 && allocated==freed);
}
static bool rx(struct wonder_data *w,const void *p,size_t n)
{
 unsigned before=rx_queued;struct sk_buff *s=packet(p,n,0,false);
 assert(wonder_rx_80211_frame(w,s)==RX_HANDLER_CONSUMED);
 assert(allocated==freed);return rx_queued!=before;
}
int main(void)
{
 struct net_device p={.running=true,.present=true},v={0};
 struct wonder_data w={.provider_ready=true,.pdev=&p,.vdev=&v};
 struct ieee80211_hw hw={.priv=&w};u8 frame[80]={0},wire[512]={0};
 unsigned vectors=0;
 /* Every possible FC, exact header, one byte truncated, no original headroom.
  * Forced pull moves poison stale pointers under ASan. No ACK shim exists. */
 force_move=true;
 for(unsigned fc=0;fc<65536;fc++) {
  memcpy(frame,&(u16){fc},2);frame[4]=2;
  unsigned h=ieee80211_hdrlen(fc);
  bool valid=!(fc&3)&&(ieee80211_is_data(fc)||ieee80211_is_mgmt(fc))&&h>=24;
  unsigned queued=tx_queued;tx(&hw,frame,h);
  assert(tx_queued==queued+valid);
  if(valid) {
   assert(observed_len==h+9 && observed[0]==0 && observed[1]==0 && observed[2]==9 && observed[3]==0);
   for(int i=4;i<9;i++)assert(observed[i]==0);
   assert(!memcmp(observed+9,frame,h) && observed_txd[0]==1 && observed_txd[1]==(fc&12) && observed_txd[3]==0);
   assert(observed_txd[2]==(ieee80211_is_data_qos(fc)?ieee80211_get_tid((void *)frame):0));
  }
  queued=tx_queued;tx(&hw,frame,h-1);assert(tx_queued==queued);
  struct ieee80211_radiotap_header r={.it_len=8};memcpy(wire,&r,8);memcpy(wire+8,frame,h);
  assert(rx(&w,wire,h+8)==valid);assert(!rx(&w,wire,h+7));vectors+=4;
 }
 /* Variable radiotap length bounds, not a hard-coded eight-byte header. */
 memset(frame,0,sizeof(frame));frame[0]=8;
 for(unsigned len=0;len<300;len++) {
  memset(wire,0,sizeof(wire));memcpy(wire,&(struct ieee80211_radiotap_header){.it_len=len},8);
  if(len>=8)memcpy(wire+len,frame,24);
  assert(rx(&w,wire,len>=8?len+24:32)==(len>=8));vectors++;
 }
 for(unsigned n=0;n<8;n++) { assert(!rx(&w,wire,n));vectors++; }
 memset(wire,0,sizeof(wire));wire[2]=8;memcpy(wire+8,frame,24);
 wire[0]=1;assert(!rx(&w,wire,32));wire[0]=0;wire[1]=1;assert(!rx(&w,wire,32));wire[1]=0;
 wire[2]=255;wire[3]=255;assert(!rx(&w,wire,32));
 w.data_version=WONDER_DATA_80211;wire[2]=8;wire[3]=0;assert(!rx(&w,wire,32));w.data_version=0;
 assert(!rx(NULL,wire,32));w.vdev=NULL;assert(!rx(&w,wire,32));tx(&hw,frame,24);w.vdev=&v;
 copy_fail=true;unsigned queued=tx_queued;tx(&hw,frame,24);assert(tx_queued==queued);copy_fail=false;
 for(int ret=-1;ret<=3;ret++) {
  queue_result=ret;unsigned errors=v.stats.tx_errors,packets=v.stats.tx_packets;
  tx(&hw,frame,24);assert(v.stats.tx_packets==packets+(ret==0||ret==2));
  assert(v.stats.tx_errors==errors+(ret!=0&&ret!=2));
 }
 p.running=false;queued=tx_queued;tx(&hw,frame,24);assert(tx_queued==queued);p.running=true;
 p.present=false;tx(&hw,frame,24);assert(tx_queued==queued);p.present=true;
 w.provider_ready=false;tx(&hw,frame,24);assert(tx_queued==queued);
 assert(allocated==freed && moves>1000);
 printf("PASS: actual monitor TX/RX, %u frame/length vectors; moving heads, copy/queue failures, exactly-once ownership, no fabricated ACK\n",vectors);
}
