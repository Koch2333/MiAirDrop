#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "xiaomi_contract.h"

#define WONDER_VERSION_XIAOMI_1_6_5 10
#define READ_ONCE(x) (x)
#define pr_info(...) ((void)0)
#define WRITE_ONCE(x, v) ((x) = (v))
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define PTR_ERR(p) ((int)(intptr_t)(p))
typedef int64_t loff_t;
typedef atomic_int atomic_t;
static int atomic_cmpxchg(atomic_t *v, int old, int next)
{ atomic_compare_exchange_strong(v, &old, next); return old; }
static void atomic_set(atomic_t *v, int n) { atomic_store(v,n); }
struct mutex { pthread_mutex_t value; };
static void mutex_lock(struct mutex *m) { assert(!pthread_mutex_lock(&m->value)); }
static void mutex_unlock(struct mutex *m) { assert(!pthread_mutex_unlock(&m->value)); }
struct ctl_table { void *data; };
struct ctl_table_header;
struct device_node { int unused; };
struct device { void *data; struct device_node *of_node; };
struct platform_device { struct device dev; void *data; };
struct wondertap_ops {
 void *init,*deinit,*set_freq,*set_filter,*set_fixed_tx_rate,*set_tx_rate_mask;
 void *get_capabilities,*channel_schedule_request,*get_mac_tsf;
 void *get_channel_status_report,*set_station_info;
};
struct wonder_data { bool provider_ready; };
#include "component_structs.inc"
static atomic_t wonder_claimed;
static struct platform_device provider_device;
static struct wonder_data hardware;
static struct xiaomi_wonder_provider provider;
static struct xiaomi_wonder ctx;
static int component_error, hardware_error, missing_device;
static int bound, references=1, hardware_live, exit_count, unbind_count;
static int node_references;
static void of_node_put(struct device_node *node)
{ if (node) { assert(node_references>0); node_references--; } }
static void *dev_get_drvdata(struct device *d) { return d->data; }
static void *platform_get_drvdata(struct platform_device *d) { return d->data; }
static int component_bind_all(struct device *d, void *data)
{ (void)d; (void)data; if (component_error) return component_error; assert(!bound); bound=1; return 0; }
static void component_unbind_all(struct device *d, void *data)
{ (void)d; (void)data; assert(bound && !hardware.provider_ready); bound=0; unbind_count++; }
static struct platform_device *of_find_device_by_node(struct device_node *node)
{ (void)node; if (missing_device) return NULL; references++; return &provider_device; }
static void put_device(struct device *d) { assert(d==&provider_device.dev && references==2); references--; }
static int wonder_attach_provider(struct wonder_data *w, const struct wondertap_ops *ops, u32 version)
{
 assert(w==&hardware && bound && references==2 && ops==provider.ops && version==10 && !w->provider_ready);
 if (hardware_error) return hardware_error;
 w->provider_ready=true; return 0;
}
static void wonder_detach_provider(struct wonder_data *w)
{
 /* The wiphy stays registered across unbind; only the provider is detached. */
 assert(w==&hardware && ctx.wonder==&hardware && bound && hardware_live && provider.ops);
 w->provider_ready=false; exit_count++;
}
static int proc_dointvec_minmax(const struct ctl_table *t, int write, void *buffer,
                              size_t *length, loff_t *position)
{
 (void)length; (void)position;
 if (write) {
  int v=*(int *)buffer;
  if (v<0 || v>1) return -EINVAL;
  *(int *)t->data=v;
 } else *(int *)buffer=*(int *)t->data;
 return 0;
}
#include "component_functions.inc"

static bool writer_system;
bool xiaomi_wonder_writer_is_system(void) { return writer_system; }
static int enable(int write, int *value)
{
 struct ctl_table table={.data=&ctx.enabled};
 size_t length=sizeof(int); loff_t pos=0;
 return xiaomi_wonder_enable(&table,write,value,&length,&pos);
}

int main(void)
{
 struct wondertap_ops ops;
 void *present=(void *)1;
 for (size_t i=0;i<11;i++) memcpy((char *)&ops+i*sizeof(void *),&present,sizeof(present));
 struct device master={.data=&ctx};
 struct device_node node,other_node;
 master.of_node=&node; node_references=2;
 assert(xiaomi_wonder_compare_of(&master,&node));
 assert(!xiaomi_wonder_compare_of(&master,&other_node));
 xiaomi_wonder_release_of(&master,&node);
 assert(node_references==1);
 of_node_put(&node);
 assert(!node_references);
 assert(!pthread_mutex_init(&ctx.lock.value,NULL));
 provider.version=10; provider.ops=&ops; provider_device.data=&provider;
 ctx.wonder=&hardware; hardware_live=1; /* created by probe */
 int value=1;
 assert(enable(1,&value)==-ENODEV);
 component_error=-EBUSY;
 assert(xiaomi_wonder_bind(&master)==-EBUSY && !bound && !atomic_load(&wonder_claimed));
 component_error=0; missing_device=1;
 assert(xiaomi_wonder_bind(&master)==-ENODEV && !bound && references==1);
 missing_device=0; provider.version=11;
 assert(xiaomi_wonder_bind(&master)==-EPROTONOSUPPORT && !bound && references==1);
 provider.version=10;
 for (size_t i=0;i<11;i++) {
  void *absent=NULL;
  memcpy((char *)&ops+i*sizeof(void *),&absent,sizeof(absent));
  assert(xiaomi_wonder_bind(&master)==-EPROTONOSUPPORT);
  assert(!bound && references==1 && !atomic_load(&wonder_claimed));
  memcpy((char *)&ops+i*sizeof(void *),&present,sizeof(present));
 }
 hardware_error=-ERANGE;
 assert(xiaomi_wonder_bind(&master)==-ERANGE && !bound && references==1 && !hardware.provider_ready);
 hardware_error=0;
 assert(!xiaomi_wonder_bind(&master) && bound && hardware.provider_ready && !ctx.enabled);
 assert(xiaomi_wonder_bind(&master)==-EBUSY && bound && hardware_live);
 value=1;assert(!enable(1,&value) && ctx.enabled);
 value=0;assert(!enable(1,&value) && !ctx.enabled);
 /* system_server (cloud switch) may enable but never disable AirDrop. */
 value=1;assert(!enable(1,&value) && ctx.enabled);
 writer_system=true;
 value=0;assert(!enable(1,&value) && ctx.enabled);
 value=0;assert(!enable(0,&value) && value==1);
 value=1;assert(!enable(1,&value) && ctx.enabled);
 writer_system=false;
 value=0;assert(!enable(1,&value) && !ctx.enabled);
 value=2; assert(enable(1,&value)==-EINVAL);
 value=0; assert(!enable(0,&value) && !value);
 /* Provider loss (SSR, hotspot mode switch): reads 0 and rejects enabling,
  * but wonder_enable and the wiphy survive the unbind/rebind. */
 value=1;assert(!enable(1,&value) && ctx.enabled);
 xiaomi_wonder_unbind(&master);
 assert(ctx.wonder==&hardware && ctx.enabled && hardware_live && !hardware.provider_ready);
 assert(!bound && references==1 && exit_count==1 && !atomic_load(&wonder_claimed));
 assert(!enable(0,&value) && !value);
 value=1; assert(enable(1,&value)==-ENODEV);
 assert(!xiaomi_wonder_bind(&master) && hardware.provider_ready);
 assert(!enable(0,&value) && value==1);
 xiaomi_wonder_unbind(&master);
 assert(exit_count==2 && references==1 && unbind_count==16 && ctx.enabled && hardware_live);
 assert(!pthread_mutex_destroy(&ctx.lock.value));
 puts("PASS: actual component bind/unbind and sysctl functions, missing callbacks, failure unwind, wiphy and wonder_enable persist across rebind, system_server cannot disable");
}
