# Upstream sources

| Directory | Upstream | Version | License |
| --- | --- | --- | --- |
| `owl/` | https://github.com/seemoo-lab/owl `src/` | `0ee3263f944ea721c355f826aa90d636d012a512` | GPL-3.0-or-later |
| `radiotap/` | https://github.com/radiotap/radiotap-library (OWL submodule) | `94984dd829a605a2d7af55241145c159607f3b30` | ISC |
| `libev/` | http://dist.schmorp.de/libev/Attic/libev-4.33.tar.gz (sha256 `507eb7b8d1015fbec5b935f34ebed15bf346bed04a11ab82b8eee848c4205aea`) | 4.33 | BSD-2-Clause or GPL-2.0-or-later |

`radiotap/` is unmodified. Android-specific code lives in `android/`.

## Changes to OWL (`owl/`)

Each change is marked with a `MiAirDrop:` comment.

| File | Change | Why |
| --- | --- | --- |
| `rx.c` (`awdl_rx_action`) | Trailing bytes after the last TLV are logged instead of rejecting the frame | The Wonder driver delivers frames with an FCS that radiotap does not flag; Xiaomi's library accepts them the same way |
| `tx.c`, `tx.h` (`awdl_init_service_params_tlv`) | The Service Parameters TLV value can come from the platform (`awdl_service_params_value`) | macOS only takes a peer's Service Response records for services set in this TLV's bloom filter, with a new update indicator on each change; OWL always sends zeros |
