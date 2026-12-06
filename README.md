# MiAirDrop

Enables Xiaomi's stock "Share with Apple devices" (AirDrop) on the Xiaomi 17 Pro Max, for sending and
receiving files with iPhone, iPad and Mac.

Xiaomi's 18 series ships this feature: the Xiaomi Share app, the XOS service, and a WLAN driver and
firmware with Wonder passthrough support. The 17 Pro Max system lacks the driver side. This project
supplies the missing pieces as a KernelSU module and uses the stock Xiaomi Share app unchanged.

## Components

| Directory | Contents | License |
| --- | --- | --- |
| `module/` | KernelSU module scripts; `fw_select` (falls back to stock firmware if a boot with the candidate firmware fails) | GPL-3.0 |
| `xos_bridge/` | The `IDomesticXOsComm` Binder service that Xiaomi Share talks to | GPL-3.0 |
| `xos_engine/` | AWDL engine linked into `xos_bridge`: [OWL](https://github.com/seemoo-lab/owl) ported to the Wonder driver, with AWDL service discovery bridged to mDNS; bundles libev and the radiotap library (see `xos_engine/UPSTREAM.md`) | GPL-3.0 (bundled: BSD-2-Clause / ISC) |
| `lsposed/` | Optional LSPosed module: AirDrop receiving follows Xiaomi Share's "discoverable by everyone" switch (10 minutes) instead of the receive page, and 5 GHz Wi-Fi stays connected during AirDrop | GPL-3.0 |
| `kernel/wonder/` | Wonder consumer (`wonder.ko`), based on the [Wonder driver](https://android.googlesource.com/kernel/common/+/refs/heads/android-mainline/drivers/android/wonder/) in AOSP `kernel/common`; written for GKI 6.12 (android16-6.12), other kernels need small API adaptations (see the top of `main.c`) | GPL-2.0 |
| `kernel/patches/` | Patches against public sources (AOSP, MiCode, CodeLinaro), including the WLAN provider | Same as the patched files (GPL-2.0 / ISC) |
| `third_party/injectrc` | [injectrc](https://github.com/5ec1cff/injectrc) (submodule), injects an rc script into init | See its repository |
| `blobs/` | List and checksums of the required proprietary files (the files themselves are not in this repository) | — |

## Usage

Requirements:

- A Xiaomi phone with HyperOS on kernel 6.12.69 (tested: Xiaomi 17 Pro Max `popsicle` and Redmi `myron`,
  OS4.0.8.0).
- KernelSU with **module preinit** support. In official KernelSU that is version code 32693 or newer; the v3.3.1
  release (32680) is too old. Forks number their versions differently: check that yours supports module preinit.
  Without it the module installs but loads nothing, and its status (the module's action button) says so.

1. Download `MiAirDrop-<version>.zip` from Releases, install it in KernelSU and reboot.
2. Optional (recommended): install the LSPosed module APK, enable it and select "Xiaomi Share"
   (`com.miui.mishare.connectivity`). Then set Xiaomi Share to be discoverable by everyone (Settings or the Control
   Center tile) to receive from Apple devices; Xiaomi Share turns it off after 10 minutes. Without the module you get
   the stock behaviour: receiving only while the "Share with Apple devices" page is open, and 5 GHz Wi-Fi is
   disconnected during AirDrop.

Speed tip: a Mac that keeps scanning for Wi-Fi networks leaves the AirDrop channel for seconds at a time. Close
the Wi-Fi pane in System Settings (it rescans every ~16 s while open) before large transfers.

The module does not load on a different kernel version. If the WLAN driver fails to load, the stock
driver is reloaded and the module disables itself. If a boot with the candidate firmware fails, the
next boot uses the stock firmware.

## Building

```sh
git clone --recursive <this repository>
```

### Kernel modules (Linux x86_64)

```sh
kernel/setup.sh ~/miairdrop-kernel    # fetch kernel/superproject and each component, apply patches (tens of GB)
kernel/build.sh ~/miairdrop-kernel    # writes ~/miairdrop-kernel/out-ko/{wonder,qca_cld3_peach_v2}.ko
```

`kernel/sources.conf` lists every component's repository and commit. An existing `kernel/superproject`
checkout at that commit can be passed to `setup.sh` as the second argument.

### KernelSU module (macOS or Linux; needs the Android NDK, CMake and Ninja)

```sh
python3 tools/build.py --version 2026.12.06.1 --kmods ~/miairdrop-kernel/out-ko --blobs <proprietary files directory>
```

See [blobs/README.md](blobs/README.md) for the `--blobs` directory. Host tests only:
`python3 tools/build.py --test-only`.

### LSPosed module

```sh
cd lsposed && ./gradlew :app:assembleRelease
```

Signing: `lsposed/keystore.properties` (see `keystore.properties.example`), or the environment variables
`SIGNING_KEY`, `KEYSTORE_PASSWORD`, `ALIAS` and `KEY_PASSWORD`. Without either, the APK is unsigned.

## Acknowledgements

- [OWL](https://github.com/seemoo-lab/owl) by the Secure Mobile Networking Lab (SEEMOO) at TU Darmstadt, the
  open AWDL implementation that the AWDL engine is ported from, and their research on AWDL that made it possible.
- [injectrc](https://github.com/5ec1cff/injectrc) by 5ec1cff, which runs the XOS service under init.
- [radiotap-library](https://github.com/radiotap/radiotap-library) and [libev](http://software.schmorp.de/pkg/libev.html),
  bundled with the engine.
- The [Wonder driver](https://android.googlesource.com/kernel/common/+/refs/heads/android-mainline/drivers/android/wonder/)
  in AOSP `kernel/common` (android-mainline), which `kernel/wonder/` is based on.
- [DexKit](https://github.com/LuckyPray/DexKit) and the [libxposed](https://github.com/libxposed/api) API, used by
  the LSPosed module.

## Disclaimer

This project is not affiliated with or endorsed by Xiaomi, Google, Samsung or Apple. Apart from the
open-source components credited above, the code is written independently from an analysis of how the stock
implementation behaves and contains no Xiaomi source code or binaries. The only proprietary files it needs at
runtime are WLAN firmware files from stock Xiaomi and Samsung firmware (see [blobs/README.md](blobs/README.md)).
AirDrop, iPhone, iPad and Mac are trademarks of Apple Inc.; Android is a trademark of Google LLC; other names
are trademarks of their respective owners.
