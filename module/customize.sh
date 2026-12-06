#!/system/bin/sh
[ "$KSU" = true ] || abort 'Install with KernelSU.'
[ "$ARCH" = arm64 ] || abort 'arm64 only.'
. "$MODPATH/config.sh"
case "$(uname -r)" in "$KERNEL_BASE"|"$KERNEL_BASE"[!0-9]*) ;; *) abort "Kernel $KERNEL_BASE only." ;; esac

set_perm_recursive "$MODPATH" 0 0 0755 0644
for f in post-fs-data.sh service.sh controller.sh action.sh preinit/bin/fw_select bin/xos_bridge bin/injectrc; do
    set_perm "$MODPATH/$f" 0 0 0755
done
set_perm_recursive "$MODPATH/firmware" 0 0 0755 0644 u:object_r:firmware_file:s0

# A fresh install is a retry: drop the firmware fallback markers and the
# state left by pre-2026.12 versions.
rm -f "$FW_STATE/pending" "$FW_STATE/skipped"
rm -rf /metadata/miairdrop_peach_fw
ui_print 'Takes effect after a normal reboot.'
