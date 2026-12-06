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
| `rx.c`, `rx.h` (`awdl_rx_data_amsdu`) | Bytes too short for a subframe header end an A-MSDU; at most `AWDL_RX_MAX_SUBFRAMES` (16) subframes are decoded | The Wonder driver leaves the FCS on data frames without flagging it, so every A-MSDU failed on its last 4 bytes and was dropped whole (Mac to phone transfers stalled); the caller's array holds 16 frames |
| `rx.c` (`awdl_rx`) | The 4-byte HT Control field of QoS data frames with the Order bit (+HTC) is skipped | macOS sets it on bulk data; without this the payload was misparsed and dropped |
| `tx.c`, `tx.h` (`awdl_init_ht_capabilities_tlv`, `awdl_init_vht_capabilities_tlv`) | Two-stream HT capabilities and an 802.11 container TLV with VHT capabilities in MIFs, as iPhones send them, but with a 3839-byte maximum A-MSDU and Max MPDU 3895 | Matches what Apple peers advertise; the size limits keep each received MPDU within one 4096-byte WLAN RX buffer |
| `rx.c` (`awdl_rx`) | Initialise `rssi` and `flags` before `radiotap_parse()` | Radiotap headers without Flags/Antenna-signal fields (the Wonder driver sends only Channel) left both uninitialised: depending on stack contents every frame was dropped as bad FCS, had 4 bytes stripped as FCS, or was ignored for RSSI |
| `tx.c`, `tx.h` (`ieee80211_init_awdl_data_hdr`) | Data frames are sent as QoS data (TID 0); `awdl_tx_qos` switches back | As Apple devices and Xiaomi's libxos send them |
