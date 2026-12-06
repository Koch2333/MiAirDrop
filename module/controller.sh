#!/system/bin/sh
# Late-boot activation: swap the stock WLAN driver for the Wonder provider,
# load the Wonder consumer, then start the XOS service under init.
MODDIR=${0%/*}
. "$MODDIR/config.sh"
STATE=$MODDIR/state
mkdir -p "$STATE"
exec >"$STATE/controller.log" 2>&1

WLAN=/sys/module/qca_cld3_peach_v2
quiesced=0

log() { echo "$(cut -d' ' -f1 /proc/uptime) $*"; }
status() { echo "$*" >"$STATE/status"; log "$*"; }

# wait_for SECONDS COMMAND...: poll once per second.
wait_for() {
    n=$1
    shift
    until "$@"; do
        n=$((n - 1))
        [ "$n" -gt 0 ] || return 1
        sleep 1
    done
}

# system_server cannot use our log file as stdout/stderr (FAILED_TRANSACTION),
# so Android shell commands must run with pipes for both.
android() {
    out=$(timeout 20 "$@" 2>&1 </dev/null)
    rc=$?
    [ -z "$out" ] || log "$*: $out"
    return $rc
}
wifi() { android /system/bin/cmd wifi "$@"; }
setting() { /system/bin/settings get global "$1"; }

disable_module() {
    /data/adb/ksu/bin/ksud module disable "$MODID" || touch "$MODDIR/disable"
}

# Put Wi-Fi services and switches back exactly as they were at boot.
restore_wifi() {
    [ "$quiesced" = 1 ] || return 0
    [ "$saved_hal" = running ] && /system/bin/start vendor.wifi_hal_legacy
    [ "$saved_wpa" = running ] && /system/bin/start wpa_supplicant
    [ "$saved_scan" = 1 ] && wifi set-scan-always-available enabled
    [ "$saved_wifi" = 1 ] && wifi set-wifi-enabled enabled
    quiesced=0
}

# A controlled failure means the system booted fine; only a crash or hang
# should leave the firmware fallback marker behind.
die() {
    rm -f "$FW_STATE/pending"
    restore_wifi
    status "Failed to start: $*"
    exit 1
}

boot_completed() { [ "$(getprop sys.boot_completed)" = 1 ]; }
wlan_live() { [ "$(cat $WLAN/initstate 2>/dev/null)" = live ]; }
wlan_unloaded() { [ ! -d $WLAN ]; }
wlan0_exists() { [ -d /sys/class/net/wlan0 ]; }
sysctl_ready() { [ -w /proc/sys/net/wonder/wonder_enable ]; }
service_stopped() { [ "$(getprop "init.svc.$1")" != running ]; }
binder_published() { /system/bin/service check "$INSTANCE" 2>&1 | grep -q ': found'; }
wifi_prefs() {
    saved_wifi=$(setting wifi_on 2>/dev/null)
    saved_scan=$(setting wifi_scan_always_enabled 2>/dev/null)
    case "$saved_wifi:$saved_scan" in [01]:[01]) ;; *) return 1 ;; esac
}

if ! wait_for 300 boot_completed; then
    status 'The system did not finish booting; not loaded this boot.'
    exit 1
fi

# --- Firmware fallback (see preinit/fw_select.c) ---
if [ "$(cat /sys/module/firmware_class/parameters/path)" != "$FIRMWARE_DIR" ]; then
    if [ -e "$FW_STATE/skipped" ]; then
        rm -f "$FW_STATE/skipped"
        disable_module
        status 'The last boot did not finish loading: module disabled, stock firmware in use. Re-enable it in KernelSU and reboot to retry.'
    elif [ ! -e "$FW_STATE/pending" ]; then
        # fw_select leaves "pending" until this script confirms the boot:
        # without it, the preinit action never ran.
        status 'Not loaded: KernelSU did not run the module preinit action (it selects the firmware). Use a KernelSU with module preinit support (the official v3.3.1 release has none).'
    else
        status 'The candidate firmware was not selected this boot; not loaded.'
    fi
    exit 0
fi
rm -f "$FW_STATE/skipped"

# Provider KOs are built for this kernel; a kernel change needs a rebuild.
# Other ABI drift (vendor module CRCs) is caught by insmod itself below.
case "$(uname -r)" in
    "$KERNEL_BASE"|"$KERNEL_BASE"[!0-9]*) ;;
    *) rm -f "$FW_STATE/pending"; disable_module
       status "The kernel is no longer $KERNEL_BASE and needs a rebuild. Module disabled; stock firmware after reboot."; exit 0 ;;
esac
binder_published && { rm -f "$FW_STATE/pending"; status 'The system already has an XOS service; not loaded.'; exit 0; }

wait_for 120 wlan_live || die 'stock WLAN not ready'
wait_for 60 wifi_prefs || die 'Wi-Fi settings unreadable'
saved_hal=$(getprop init.svc.vendor.wifi_hal_legacy)
saved_wpa=$(getprop init.svc.wpa_supplicant)
log "saved wifi_on=$saved_wifi scan=$saved_scan hal=$saved_hal wpa=$saved_wpa"

# --- WLAN INI: one RX buffer per AWDL MPDU ---
# The provider driver reads wlan/qca_cld/peach_v2/WCNSS_qcom_cfg.ini through
# the firmware loader, which looks in FIRMWARE_DIR first. Our copy is the
# phone's own INI with dp_rx_buffer_size=4096: with 2048-byte buffers an A-MSDU
# from a Mac spans several buffers and arrives without its start. The engine
# tells peers Max MPDU 3895, so every MPDU fits one buffer. Rebuilt every boot
# so it follows system updates; without it the stock INI applies.
INI_REL=wlan/qca_cld/peach_v2/WCNSS_qcom_cfg.ini
make_ini() {
    src=/vendor/firmware/$INI_REL
    dst=$FIRMWARE_DIR/$INI_REL
    rm -f "$dst" "$dst.tmp"
    [ -r "$src" ] || return 1
    mkdir -p "${dst%/*}" || return 1
    added=0
    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in
        dp_rx_buffer_size=*) continue ;;
        END) [ "$added" = 1 ] || { echo 'dp_rx_buffer_size=4096'; added=1; } ;;
        esac
        printf '%s\n' "$line"
    done <"$src" >"$dst.tmp" || return 1
    [ "$added" = 1 ] || echo 'dp_rx_buffer_size=4096' >>"$dst.tmp"
    chmod 0755 "$FIRMWARE_DIR/wlan" "$FIRMWARE_DIR/wlan/qca_cld" "${dst%/*}"
    chmod 0644 "$dst.tmp"
    chcon -R u:object_r:firmware_file:s0 "$FIRMWARE_DIR/wlan" &&
        mv -f "$dst.tmp" "$dst"
}
if make_ini; then
    log "INI: $INI_REL with dp_rx_buffer_size=4096"
else
    rm -f "$FIRMWARE_DIR/$INI_REL" "$FIRMWARE_DIR/$INI_REL.tmp"
    log "INI: stock $INI_REL not readable, using it unchanged"
fi

# --- Swap stock WLAN for the provider build ---
status 'Switching to the Wonder WLAN driver…'
quiesced=1
android /system/bin/am force-stop "$PACKAGE"
wifi set-scan-always-available disabled
wifi set-wifi-enabled disabled
/system/bin/stop wpa_supplicant
/system/bin/stop vendor.wifi_hal_legacy
wait_for 25 service_stopped wpa_supplicant || die 'wpa_supplicant did not stop'
wait_for 25 service_stopped vendor.wifi_hal_legacy || die 'Wi-Fi HAL did not stop'
/system/bin/rmmod qca_cld3_peach_v2 || die 'cannot unload the stock WLAN driver'
wait_for 10 wlan_unloaded || die 'stock WLAN driver not unloaded'
# A symbol CRC mismatch (e.g. after an OTA) is rejected before module init,
# so the stock driver can be loaded straight back.
if ! /system/bin/insmod "$MODDIR/kmod/qca_cld3_peach_v2.ko"; then
    /system/bin/insmod "$STOCK_WLAN_KO"
    rm -f "$FW_STATE/pending"
    disable_module
    die 'driver does not match this system (system update?); stock driver restored and module disabled, needs a rebuild'
fi
# wlan0 is created after the load-time firmware boot has delivered the target
# config (RF chains) that the consumer's capability query reads. The firmware
# may then idle; the provider wakes it when a share starts.
wait_for 30 wlan0_exists || die 'wlan0 not created'
restore_wifi

# --- Wonder consumer ---
/system/bin/insmod "$MODDIR/kmod/wonder.ko" || die 'loading wonder.ko failed'
wait_for 15 sysctl_ready || die 'wonder sysctl did not appear'
echo 1 >/proc/sys/net/wonder/wonder_enable || die 'cannot enable Wonder'

# --- XOS service: supervised by init ---
"$MODDIR/bin/injectrc" "$MODDIR/xos.rc" || die 'injecting the XOS service failed'
/system/bin/start miairdrop_xos
wait_for 15 binder_published || die 'XOS service not published'
rm -f "$FW_STATE/pending"
status 'Ready: Xiaomi stock "Share with Apple devices" in use.'
