# Xiaomi files

The module needs the following proprietary Xiaomi files at runtime. They are not in this repository;
the module zip in Releases already contains them. To build the module yourself, put them in a directory
at the relative paths below and pass it to `tools/build.py --blobs <directory>`. The script checks them
against `SHA256SUMS`.

| Path | Source (Xiaomi 18 Pro Max stock firmware) | Purpose |
| --- | --- | --- |
| `lib64/libxos.so` | vendor partition, `/vendor/lib64/libxos.so` | Stock XOS (AWDL) backend, loaded by `xos_bridge` |
| `lib64/libev.so` | vendor partition, `/vendor/lib64/libev.so` | Dependency of `libxos.so` |
| `firmware/peach/amss20.bin` | modem partition, WLAN firmware | WLAN firmware with Wonder passthrough support |
| `firmware/peach/regdb_xiaomi.bin` | modem partition, WLAN firmware | Regulatory database matching the firmware above |
