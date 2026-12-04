#!/system/bin/sh
MODDIR=${0%/*}
mkdir -p "$MODDIR/state"
/data/adb/ksu/bin/busybox nohup /data/adb/ksu/bin/busybox sh "$MODDIR/controller.sh" \
    </dev/null >"$MODDIR/state/launcher.log" 2>&1 &
