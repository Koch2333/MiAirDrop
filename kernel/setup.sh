#!/bin/sh
# Assemble the Kleaf build tree for qca_cld3_peach_v2.ko and wonder.ko.
#
# Usage: kernel/setup.sh TOP [SUPERPROJECT]
#   TOP           work directory (created). The build tree is TOP/tree.
#   SUPERPROJECT  an existing kernel/superproject checkout at the commit in
#                 sources.conf, with submodules; cloned into TOP/superproject
#                 when omitted (tens of GB: prebuilts and toolchains).
#
# Every component is fetched from its public repository at a pinned commit and
# the matching patch from kernel/patches/ is applied. Linux x86_64 only.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/sources.conf"
SOC_COMMIT=45705be1220b4cfa8100516ad86711656c0b634e
TOP=$(mkdir -p "$1" && cd "$1" && pwd)
SUPER=${2:-$TOP/superproject}
TREE=$TOP/tree

fetch() { # dir url commit
    if [ ! -d "$1/.git" ]; then
        git init -q "$1"
        git -C "$1" remote add origin "$2"
    fi
    git -C "$1" fetch -q --depth 1 origin "$3"
    git -C "$1" -c advice.detachedHead=false checkout -q --force "$3"
    git -C "$1" clean -qfdx
}

if [ ! -e "$SUPER/MODULE.bazel" ]; then
    echo "Cloning kernel/superproject into $SUPER"
    fetch "$SUPER" "$SUPERPROJECT_URL" "$SUPERPROJECT_COMMIT"
    git -C "$SUPER" submodule update --init --depth 1 --jobs 8
fi
SUPER=$(cd "$SUPER" && pwd)

mkdir -p "$TREE"
# Everything not listed below comes from the superproject unchanged.
for entry in "$SUPER"/* "$SUPER"/.bazelignore "$SUPER"/.gitattributes "$SUPER"/.gitmodules "$SUPER"/.supermanifest; do
    name=$(basename "$entry")
    case "$name" in
        build|common|soc-repo|vendor|tools|out|bazel-*|device.bazelrc|user.bazelrc) continue ;;
    esac
    ln -sfn "$entry" "$TREE/$name"
done

echo "$COMPONENTS" | while IFS='|' read -r path url commit patch; do
    [ -n "$path" ] || continue
    [ "$commit" = @SOC_COMMIT@ ] && commit=$SOC_COMMIT
    echo "Fetching $path"
    fetch "$TREE/$path" "$url" "$commit"
    if [ "$patch" != - ]; then
        git -C "$TREE/$path" apply --whitespace=nowarn "$HERE/patches/$patch"
    fi
done

# Local build glue (Bazel flags, the soc-repo extension hook, stock ABI records).
cp -R "$HERE/tree/." "$TREE/"
ln -sfn ../soc-repo/kleaf-scripts/msm_kernel_extensions.bzl "$TREE/build/msm_kernel_extensions.bzl"
mkdir -p "$TREE/tools/mkbootimg"
# MiCode's soc-repo links drivers/power/supply/mca to ../../../../../vendor/xiaomi/...
# (outside the tree). Xiaomi's MCA charger driver is not public; the stub only
# lets the module registry load. The WLAN and Wonder targets do not use MCA.
mkdir -p "$TOP/vendor/xiaomi/proprietary/mca/driver/mca"
cp "$HERE/mca-stub/Kconfig" "$HERE/mca-stub/modules.bzl" "$TOP/vendor/xiaomi/proprietary/mca/driver/mca/"
ln -sfn ../build/kernel/kleaf/bazel.sh "$TREE/tools/bazel"
ln -sfn "$HERE/wonder" "$TREE/miairdrop-wonder"
echo "Build tree ready: $TREE"
