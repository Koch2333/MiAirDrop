# Proprietary files

The module needs the following proprietary files at runtime, taken from stock Xiaomi and Samsung firmware.
They are not in this repository; the module zip in Releases already contains them. To build the module
yourself, put them in a directory at the relative paths below and pass it to
`tools/build.py --blobs <directory>`. The script checks them against `SHA256SUMS`.

| Path | Source | Purpose |
| --- | --- | --- |
| `lib64/libxos.so` | Xiaomi 18 Pro Max, vendor partition, `/vendor/lib64/libxos.so` | Stock XOS (AWDL) backend, loaded by `xos_bridge` |
| `lib64/libev.so` | Xiaomi 18 Pro Max, vendor partition, `/vendor/lib64/libev.so` | Dependency of `libxos.so` |
| `firmware/peach/amss20.bin` | Samsung Galaxy S26 Ultra, modem partition, WLAN firmware | WLAN firmware with Wonder passthrough support |
| `firmware/peach/regdb_xiaomi.bin` | Xiaomi 18 Pro Max, modem partition, WLAN firmware | Regulatory database used with the firmware above |
