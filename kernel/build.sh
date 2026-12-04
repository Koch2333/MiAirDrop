#!/bin/sh
# Build the provider WLAN driver and the Wonder consumer.
# Usage: kernel/build.sh TOP [OUT]   (TOP as given to setup.sh; OUT defaults to TOP/out-ko)
set -eu
TREE=$(cd "$1/tree" && pwd)
OUT=$(mkdir -p "${2:-$1/out-ko}" && cd "${2:-$1/out-ko}" && pwd)
WLAN=//vendor/qcom/opensource/wlan/qcacld-3.0:canoe_perf_qca_cld_peach-v2
WONDER=//miairdrop-wonder:canoe_perf_wonder_xiaomi
cd "$TREE"
tools/bazel build --jobs="${JOBS:-8}" "$WLAN" "$WONDER"
STRIP=prebuilts/ndk-r26/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip
cp bazel-bin/vendor/qcom/opensource/wlan/qcacld-3.0/canoe_perf_qca_cld_peach-v2/qca_cld3_peach_v2.ko "$OUT/"
cp bazel-bin/miairdrop-wonder/canoe_perf_wonder_xiaomi/wonder.ko "$OUT/"
chmod u+w "$OUT"/*.ko
"$STRIP" --strip-debug "$OUT/qca_cld3_peach_v2.ko" "$OUT/wonder.ko"
sha256sum "$OUT"/*.ko
