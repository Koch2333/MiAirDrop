#!/usr/bin/env python3
import hashlib
import json
import re
from pathlib import Path
import shutil
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[3]
SRC = ROOT / 'kernel/wonder'
OUT = ROOT / 'out/host-tests/adaptation'
WORK = ROOT / 'out/host-tests/adaptation/work'


def function(source, name):
    start = re.search(r'(?m)^(?:static )?(?:inline )?(?:int|bool|void|rx_handler_result_t) ' + re.escape(name) + r'\(', source).start()
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


SHIM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "xiaomi_contract.h"
typedef uint8_t u8;
typedef uint16_t u16;
#define READ_ONCE(x) (x)
#define pr_err(...) ((void)0)
#define pr_debug(...) ((void)0)
#define NL80211_IFTYPE_MONITOR 6
#define WONDER_NORMAL_MODE_MTU_SIZE 8000
#define WONDER_VERSION_XIAOMI_1_6_5 10
enum { WONDER_VEN_ATTR_CAP_UNSPEC, WONDER_VEN_ATTR_CAP_MTU,
WONDER_VEN_ATTR_CAP_HW_AMSDU, WONDER_VEN_ATTR_CAP_HW_AMPDU,
WONDER_VEN_ATTR_CAP_CH_HOPPING, WONDER_VEN_ATTR_CAP_HBS_SUPPORT,
WONDER_VEN_ATTR_CAP_NSS, WONDER_VEN_ATTR_CAP_HW_RA };
CAP_DECL
struct wondertap_ops {
 int (*get_capabilities)(void *, struct wondertap_capability *);
};
struct wondertap_data {
 void *vendor_handle;
 const struct wondertap_ops *wonder_ops;
 int wifi_ver;
};
struct wonder_data { bool provider_ready; struct wondertap_data wondertap_data; };
struct ieee80211_hw { struct wonder_data *priv; };
struct wiphy { struct ieee80211_hw *hw; };
struct wireless_dev { int iftype; };
struct sk_buff { size_t capacity, len; u8 data[128]; };
static u8 reply[128];
static size_t reply_len;
static int alloc_fail, alloc_short, put_fail;
static struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *w) { return w->hw; }
static size_t nla_total_size(size_t n) { return (n + 7) & ~(size_t)3; }
static struct sk_buff *cfg80211_vendor_cmd_alloc_reply_skb(struct wiphy *w, size_t n)
{
 (void)w;
 if (alloc_fail) return NULL;
 struct sk_buff *s = calloc(1, sizeof(*s));
 assert(s && n <= sizeof(s->data));
 s->capacity = n - alloc_short;
 return s;
}
static void kfree_skb(struct sk_buff *s) { free(s); }
static int nla_put(struct sk_buff *s, u16 type, size_t n, const void *p)
{
 size_t size = nla_total_size(n);
 if (type == put_fail || s->len + size > s->capacity) return -EMSGSIZE;
 u16 len = n + 4;
 memcpy(s->data+s->len, &len, 2); memcpy(s->data+s->len+2, &type, 2);
 memcpy(s->data+s->len+4, p, n); s->len += size;
 return 0;
}
static int nla_put_u8(struct sk_buff *s, u16 type, u8 v) { return nla_put(s,type,1,&v); }
static int cfg80211_vendor_cmd_reply(struct sk_buff *s)
{ reply_len=s->len; memcpy(reply,s->data,s->len); free(s); return 0; }
static u32 provider_raw;
static int provider_error;
static u32 provider_version;
static int provider_caps(void *handle, struct wondertap_capability *cap)
{
 assert(!handle);
 if (provider_error) return provider_error;
 cap->version=provider_version;
 cap->raw_bits=provider_raw; cap->maximum_channel_switch_time_us=50000;
 return 0;
}
'''

TEST = r'''
int main(int argc, char **argv)
{
 assert(argc == 2);
 struct wondertap_ops ops = { .get_capabilities=provider_caps };
 struct wonder_data wd = { .provider_ready=true,
 .wondertap_data={.wonder_ops=&ops,.wifi_ver=10} };
 struct ieee80211_hw hw={.priv=&wd};
 struct wiphy phy={.hw=&hw};
 struct wireless_dev monitor={.iftype=6}, station={.iftype=2};
 for (u32 nss=0; nss<16; nss++) {
  for (u32 features=0; features<32; features++) {
   provider_raw=(nss<<15) | ((features&1)<<0) | (((features>>1)&1)<<6) |
    (((features>>2)&1)<<7) | (((features>>3)&1)<<13) | (((features>>4)&1)<<14);
   struct wondertap_capability cap;
   int ret=wondertap_get_capabilities(&wd.wondertap_data,&cap);
   if (!nss || nss>8) { assert(ret==-ERANGE); continue; }
   assert(!ret && cap.bits.nss+1==nss && cap.maximum_channel_switch_time_us==50000);
   assert((cap.raw_bits & ~(15U<<15)) == (provider_raw & ~(15U<<15)));
   struct wireless_dev *modes[]={NULL,&monitor,&station};
   for (int m=0; m<3; m++) {
    assert(!wonder_vendor_cmd_get_cap(&phy,modes[m],NULL,0));
    assert(reply_len==56);
    for (u16 a=1; a<=7; a++) {
     u16 len,type; u32 value=0; size_t p=(a-1)*8;
     memcpy(&len,reply+p,2); memcpy(&type,reply+p+2,2);
     assert(type==a && len==(a==1?8:5));
     memcpy(&value,reply+p+4,a==1?4:1);
     u32 expected[]={0,m==2?8000:INT_MAX,(features>>1)&1,(features>>2)&1,
       (features>>3)&1,(features>>4)&1,nss,features&1};
     assert(value==expected[a]);
    }
   }
  }
 }
 provider_raw=(2<<15)|0x3f83;
 for (put_fail=1; put_fail<=7; put_fail++)
  assert(wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0)==-EMSGSIZE);
 put_fail=0; alloc_short=1;
 assert(wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0)==-EMSGSIZE);
 alloc_short=0; alloc_fail=1;
 assert(wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0)==-ENOMEM);
 alloc_fail=0; provider_error=-EBUSY;
 assert(wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0)==-EBUSY);
 provider_error=0; provider_version=1;
 assert(wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0)==-EPROTONOSUPPORT);
 provider_version=0; wd.provider_ready=false;
 assert(wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0)==-ENODEV);
 wd.provider_ready=true; wd.wondertap_data.wonder_ops=NULL;
 assert(wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0)==-EOPNOTSUPP);
 wd.wondertap_data.wonder_ops=&ops;
 assert(!wonder_vendor_cmd_get_cap(&phy,NULL,NULL,0));
 FILE *f=fopen(argv[1],"wb"); assert(f); assert(fwrite(reply,1,reply_len,f)==reply_len);
 assert(!fclose(f));
 puts("PASS: actual consumer GET_CAP, 512 NSS/feature vectors, 768 replies, provider and allocation failures");
}
'''


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    header = (SRC / 'wondertap_abi.h').read_text()
    start = header.index('struct wondertap_capability {')
    end = header.index('\n};', start) + 3
    shim = SHIM.replace('CAP_DECL', header[start:end])
    source = shim + function((SRC / 'wondertap.c').read_text(), 'wondertap_get_capabilities')
    source += function((SRC / 'nl80211_ven_cmd.c').read_text(), 'wonder_vendor_cmd_get_cap')
    source += TEST
    generated = WORK / 'actual_getcap_test.c'
    generated.write_text(source)
    cc = shutil.which('clang')
    cmd = [cc, '-std=c11', '-O1', '-g', '-fsanitize=address,undefined',
           '-fno-omit-frame-pointer', '-I', str(SRC), str(generated), '-o', str(WORK/'getcap_test')]
    subprocess.run(cmd, check=True)
    result = subprocess.run([str(WORK/'getcap_test'), str(WORK/'getcap.bin')],
                            check=True, capture_output=True, text=True)
    print(result.stdout, end='')
    codec = WORK / 'decode_actual.cpp'
    codec.write_text('''#include "wonder_wire.h"
#include <cassert>
#include <fstream>
#include <iterator>
#include <vector>
int main(int argc,char**argv){assert(argc==2); std::ifstream f(argv[1],std::ios::binary);
std::vector<char>b((std::istreambuf_iterator<char>(f)),{}); miairdrop::WonderCapabilities c;
assert(miairdrop::parse_wonder_capabilities(b.data(),b.size(),c));
assert(c.attribute_1==2147483647 && c.byte_attributes[6]==2 && c.byte_attributes[7]==1);}
''')
    cxx = shutil.which('clang++')
    subprocess.run([cxx, '-std=c++17', '-fsanitize=address,undefined', '-g',
                    '-I', str(ROOT/'xos_bridge/include'), str(codec),
                    str(ROOT/'xos_bridge/wonder_codec.cpp'), '-o', str(WORK/'decode_actual')], check=True)
    subprocess.run([str(WORK/'decode_actual'), str(WORK/'getcap.bin')], check=True)
    print('PASS: consumer reply decoded by the existing XOS frontend')
    main_source = (SRC/'main.c').read_text()
    structures = ''
    for name in ['xiaomi_wonder_provider', 'xiaomi_wonder']:
        start = main_source.index('struct '+name+' {')
        end = main_source.index('\n};', start)+3
        structures += main_source[start:end]+'\n'
    (WORK/'component_structs.inc').write_text(structures)
    names = ['xiaomi_wonder_compare_of', 'xiaomi_wonder_release_of',
             'xiaomi_wonder_enable', 'xiaomi_wonder_ops_complete',
             'xiaomi_wonder_bind', 'xiaomi_wonder_unbind']
    (WORK/'component_functions.inc').write_text(''.join(function(main_source,n) for n in names))
    subprocess.run([cc, '-std=c11', '-g', '-fsanitize=address,undefined', '-pthread',
                    '-I', str(SRC), '-I', str(WORK), str(SRC/'tests/test_component.c'),
                    '-o', str(WORK/'component_test')], check=True)
    component = subprocess.run([str(WORK/'component_test')], check=True, capture_output=True, text=True)
    print(component.stdout, end='')
    mac_source = (SRC/'mac80211.c').read_text()
    names = ['wonder_rx_reset', 'wonder_features_exit', 'wonder_mac80211_exit']
    (WORK/'exit_functions.inc').write_text(''.join(function(mac_source,n) for n in names))
    subprocess.run([cc, '-std=c11', '-g', '-fsanitize=address,undefined', '-I', str(WORK),
                    str(SRC/'tests/test_exit.c'), '-o', str(WORK/'exit_test')], check=True)
    cleanup = subprocess.run([str(WORK/'exit_test')], check=True, capture_output=True, text=True)
    print(cleanup.stdout, end='')
    (WORK/'monitor_io_functions.inc').write_text(''.join(function(mac_source,n) for n in
        ['wonder_80211_filter', 'wonder_rx_80211_frame', 'wonder_tx']))
    subprocess.run([cc, '-std=c11', '-g', '-fsanitize=address,undefined', '-I', str(SRC),
                    '-I', str(WORK), str(SRC/'tests/test_monitor_io.c'),
                    '-o', str(WORK/'monitor_io_test')], check=True)
    monitor = subprocess.run([str(WORK/'monitor_io_test')], check=True, capture_output=True, text=True)
    print(monitor.stdout, end='')
    names = ['wonder_pdev_put', 'wonder_pdev_get', 'wonder_sanity_check', 'wonder_tx_setup',
             'wonder_rx_setup', 'wonder_rx_reset', 'wonder_prepare_features', 'wonder_start', 'wonder_stop']
    (WORK/'start_functions.inc').write_text(''.join(function(mac_source,n) for n in names))
    subprocess.run([cc, '-std=c11', '-g', '-fsanitize=address,undefined', '-I', str(SRC),
                    '-I', str(WORK), str(SRC/'tests/test_start.c'), '-o', str(WORK/'start_test')], check=True)
    start = subprocess.run([str(WORK/'start_test')], check=True, capture_output=True, text=True)
    print(start.stdout, end='')
    abi_source = (SRC/'wondertap_abi.h').read_text()
    vendor_header = (SRC/'wonder_ven_cmd.h').read_text()
    declarations = ''
    for prefix, source in [('enum wondertap_rate_preamble', abi_source),
                           ('enum wondertap_rate_bw', abi_source), ('enum wondertap_rate_gi', abi_source),
                           ('struct wondertap_fixed_tx_rate_params', abi_source),
                           ('enum wonder_vendor_fixed_tx_rate_attr', vendor_header)]:
        begin = source.index(prefix+' {')
        end = source.index('\n};', begin)+3
        declarations += source[begin:end]+'\n'
    (WORK/'rate_decls.inc').write_text(declarations)
    vendor_source = (SRC/'nl80211_ven_cmd.c').read_text()
    (WORK/'rate_functions.inc').write_text(''.join(function(vendor_source,n) for n in
        ['wonder_tx_rate_sanity_check', 'wonder_vendor_cmd_set_fixed_tx_rate']))
    subprocess.run([cc, '-std=c11', '-g', '-fsanitize=address,undefined', '-I', str(WORK),
                    str(SRC/'tests/test_fixed_rate.c'), '-o', str(WORK/'fixed_rate_test')], check=True)
    rate = subprocess.run([str(WORK/'fixed_rate_test')], check=True, capture_output=True, text=True)
    print(rate.stdout, end='')
    declarations = ''
    for prefix in ['enum wonder_vendor_feature_attr', 'enum wonder_vendor_feature_id']:
        begin = vendor_header.index(prefix+' {')
        end = vendor_header.index('\n};', begin)+3
        declarations += vendor_header[begin:end]+'\n'
    (WORK/'feature_decls.inc').write_text(declarations)
    (WORK/'feature_functions.inc').write_text(
        function(vendor_source, 'wonder_vendor_cmd_set_features') +
        function(mac_source, 'wonder_prepare_features'))
    subprocess.run([cc, '-std=c11', '-g', '-fsanitize=address,undefined', '-I', str(WORK),
                    str(SRC/'tests/test_features.c'), '-o', str(WORK/'features_test')], check=True)
    features = subprocess.run([str(WORK/'features_test')], check=True, capture_output=True, text=True)
    print(features.stdout, end='')
    manifest = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                for p in sorted(SRC.rglob('*')) if p.is_file()}
    record = {'status': 'PASS', 'scope': 'host shim; actual extracted consumer functions; no kernel execution',
              'compiler': cc, 'compiler_version': subprocess.check_output([cc, '--version'], text=True),
              'vectors': 512, 'replies': 768, 'xos_codec_integration': 'PASS',
              'stdout': result.stdout + component.stdout + cleanup.stdout + monitor.stdout + start.stdout + rate.stdout + features.stdout,
              'feature_commands': 'PASS; four Xiaomi IDs, every u8 enable, missing/malformed attributes, unknown IDs, all request/capability combinations',
              'fixed_rate_callback': 'PASS; actual callback/sanity and target ABI declarations, NLA parser shim',
              'start_functions': 'PASS; actual start/stop and resource helpers with provider/netdev shims',
              'monitor_io_functions': 'PASS; actual functions, skb/netdev shim; no firmware or over-air proof',
              'component_functions': 'PASS', 'exit_functions': 'PASS', 'source_sha256': manifest,
              'component_harness_sha256': hashlib.sha256((SRC/'tests/test_component.c').read_bytes()).hexdigest(),
              'harness_sha256': hashlib.sha256(generated.read_bytes()).hexdigest()}
    (OUT/'host_verification.json').write_text(json.dumps(record, indent=2)+'\n')


if __name__ == '__main__':
    main()
