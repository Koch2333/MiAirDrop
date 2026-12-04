#!/system/bin/sh
MODDIR=${0%/*}
[ -r "$MODDIR/state/status" ] && cat "$MODDIR/state/status"
[ -e "$MODDIR/disable" ] && exit 0
/system/bin/am start -n com.miui.mishare.connectivity/com.miui.mishare.activity.MiShareAirDropSettingActivity
