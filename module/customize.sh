#!/system/bin/sh
[ "$KSU" = true ] || abort '请使用 KernelSU 安装。'
[ "$ARCH" = arm64 ] || abort '仅支持 arm64。'
. "$MODPATH/config.sh"
case "$(uname -r)" in "$KERNEL_BASE"|"$KERNEL_BASE"[!0-9]*) ;; *) abort "仅支持 $KERNEL_BASE 内核。" ;; esac

set_perm_recursive "$MODPATH" 0 0 0755 0644
for f in post-fs-data.sh service.sh controller.sh action.sh preinit/bin/fw_select bin/xos_bridge bin/injectrc; do
    set_perm "$MODPATH/$f" 0 0 0755
done
set_perm_recursive "$MODPATH/firmware" 0 0 0755 0644 u:object_r:firmware_file:s0

# A fresh install is a retry: drop the firmware fallback markers and the
# state left by pre-2026.12 versions.
rm -f "$FW_STATE/pending" "$FW_STATE/skipped"
rm -rf /metadata/miairdrop_peach_fw
ui_print '正常重启后生效。'
