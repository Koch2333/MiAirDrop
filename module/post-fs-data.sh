#!/system/bin/sh
MODDIR=${0%/*}
. "$MODDIR/config.sh"
[ "$(cat /sys/module/firmware_class/parameters/path)" = "$FIRMWARE_DIR" ] || exit 0
# The kernel requests firmware in early-boot, after this script.
chcon -R u:object_r:firmware_file:s0 "$FIRMWARE_DIR"
