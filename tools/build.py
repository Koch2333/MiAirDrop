#!/usr/bin/env python3
"""Build the MiAirDrop KernelSU module.

  python3 tools/build.py --test-only
  python3 tools/build.py --version 2026.12.04.13 --kmods DIR --blobs DIR

--kmods: wonder.ko and qca_cld3_peach_v2.ko from kernel/build.sh.
--blobs: the Xiaomi files listed in blobs/README.md (checked against blobs/SHA256SUMS).
The NDK comes from --ndk, $ANDROID_NDK_HOME, or the newest one under
$ANDROID_HOME/ndk (also ~/Library/Android/sdk/ndk and ~/Android/Sdk/ndk).
Output: out/MiAirDrop-<version>.zip
"""
from pathlib import Path
import argparse
import hashlib
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
MODULE = ROOT / 'module'
XOS = ROOT / 'xos_bridge'
ENGINE = ROOT / 'xos_engine'
INJECTRC = ROOT / 'third_party/injectrc'
OUT = ROOT / 'out'
API = 'android35'
SCRIPTS = ['config.sh', 'customize.sh', 'post-fs-data.sh', 'service.sh', 'controller.sh', 'action.sh']
KMODS = ['wonder.ko', 'qca_cld3_peach_v2.ko']
XOS_SOURCES = ['session.cpp', 'backend_android.cpp', 'wonder_netlink.cpp', 'wonder_codec.cpp',
               'binder_service.cpp']
ENGINE_SOURCES = (sorted((ENGINE / 'owl').glob('*.c')) + [ENGINE / 'radiotap/radiotap.c', ENGINE / 'libev/ev.c'] +
                  sorted((ENGINE / 'android').glob('*.c')))
ENGINE_FLAGS = ['-O2', '-Wall', '-fstack-protector-strong', f'-ffile-prefix-map={ENGINE}/=',
                f'-I{ENGINE}/owl', f'-I{ENGINE}/radiotap', f'-I{ENGINE}/libev', f'-I{ENGINE}/android',
                f'-I{ROOT}/kernel/wonder',
                # libev built standalone: epoll + eventfd, no signal/child watchers
                '-DEV_STANDALONE=1', '-DEV_USE_EPOLL=1', '-DEV_USE_POLL=1', '-DEV_USE_SELECT=0',
                '-DEV_USE_INOTIFY=0', '-DEV_USE_SIGNALFD=0', '-DEV_USE_EVENTFD=1', '-DEV_USE_MONOTONIC=1',
                '-DEV_USE_CLOCK_SYSCALL=0', '-DEV_USE_NANOSLEEP=1', '-DEV_USE_LINUXAIO=0',
                '-DEV_USE_IOURING=0', '-DEV_USE_TIMERFD=0', '-DHAVE_CLOCK_GETTIME=1',
                '-Wno-comment', '-Wno-extern-initializer', '-Wno-unused-value', '-Wno-address-of-packed-member']
XOS_TESTS = {
    'test_session': ['session.cpp', 'test_session.cpp'],
    'test_wonder_codec': ['wonder_codec.cpp', 'test_wonder_codec.cpp'],
}


def run(cmd, **kw):
    subprocess.run([str(c) for c in cmd], check=True, **kw)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def find_ndk(explicit):
    candidates = [explicit, os.environ.get('ANDROID_NDK_HOME')]
    for sdk in (os.environ.get('ANDROID_HOME'), os.environ.get('ANDROID_SDK_ROOT'),
                Path.home() / 'Library/Android/sdk', Path.home() / 'Android/Sdk'):
        if sdk and (Path(sdk) / 'ndk').is_dir():
            versions = sorted((Path(sdk) / 'ndk').iterdir(),
                              key=lambda p: [int(x) for x in p.name.split('.') if x.isdigit()])
            candidates += versions[-1:]
    for c in candidates:
        if c and (Path(c) / 'build/cmake/android.toolchain.cmake').is_file():
            return Path(c)
    sys.exit('Android NDK not found; pass --ndk or set ANDROID_NDK_HOME')


def toolchain(ndk):
    host = {'Darwin': 'darwin-x86_64', 'Linux': 'linux-x86_64'}[platform.system()]
    return ndk / 'toolchains/llvm/prebuilt' / host / 'bin'


def host_tests():
    cxx = shutil.which('clang++') or sys.exit('clang++ is needed for the host tests')
    flags = ['-std=c++17', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
             '-fno-omit-frame-pointer', '-pthread', f'-I{XOS}/include']
    with tempfile.TemporaryDirectory() as tmp:
        for name, sources in XOS_TESTS.items():
            exe = Path(tmp) / name
            run([cxx, *flags, *[XOS / s for s in sources], '-o', exe])
            run([exe])
    for test in ['verify_wonder_xiaomi.py', 'verify_wonder_station_consumer.py']:
        run([sys.executable, ROOT / 'kernel/wonder/tests' / test])


def build_fw_select(bin_dir, out):
    run([bin_dir / 'clang', f'--target=aarch64-linux-{API}', '-static', '-O2', '-Wall', '-Wextra',
         '-Werror', MODULE / 'preinit/fw_select.c', '-o', out])
    run([bin_dir / 'llvm-strip', '--strip-all', out])


def build_xos_bridge(bin_dir, work, out):
    """xos_bridge with the AWDL engine (xos_engine/) linked in."""
    objects = []
    obj_dir = work / 'xos_engine'
    obj_dir.mkdir(parents=True, exist_ok=True)
    for source in ENGINE_SOURCES:
        obj = obj_dir / f'{source.parent.name}_{source.stem}.o'
        run([bin_dir / 'clang', f'--target=aarch64-linux-{API}', *ENGINE_FLAGS, '-c', source, '-o', obj])
        objects.append(obj)
    run([bin_dir / 'clang++', f'--target=aarch64-linux-{API}', '-std=c++17', '-O2', '-Wall', '-Wextra',
         '-Werror', '-fstack-protector-strong', '-static-libstdc++', '-Wl,-z,relro,-z,now',
         f'-I{XOS}/include', f'-I{ENGINE}/android', *[XOS / s for s in XOS_SOURCES], *objects,
         '-lbinder_ndk', '-llog', '-ldl', '-o', out])
    run([bin_dir / 'llvm-strip', '--strip-all', out])


def cmake_tools(ndk):
    """cmake and ninja from PATH, else from the SDK that holds the NDK."""
    if shutil.which('cmake') and shutil.which('ninja'):
        return 'cmake', 'ninja'
    sdk_cmake = ndk.parent.parent / 'cmake'
    for version in sorted(sdk_cmake.iterdir(), reverse=True) if sdk_cmake.is_dir() else []:
        if (version / 'bin/cmake').is_file() and (version / 'bin/ninja').is_file():
            return version / 'bin/cmake', version / 'bin/ninja'
    sys.exit('cmake and ninja are needed (install them, or the Android SDK CMake package)')


def build_injectrc(ndk, bin_dir, work, out):
    if not (INJECTRC / 'CMakeLists.txt').is_file():
        sys.exit('third_party/injectrc is missing; run: git submodule update --init --recursive')
    build = work / 'injectrc'
    cmake, ninja = cmake_tools(ndk)
    run([cmake, '-S', INJECTRC, '-B', build, '-G', 'Ninja', f'-DCMAKE_MAKE_PROGRAM={ninja}',
         '-DANDROID_ABI=arm64-v8a',
         '-DANDROID_PLATFORM=android-30', f'-DANDROID_NDK={ndk}',
         f'-DCMAKE_TOOLCHAIN_FILE={ndk}/build/cmake/android.toolchain.cmake',
         '-DCMAKE_BUILD_TYPE=Release', f'-DCMAKE_RUNTIME_OUTPUT_DIRECTORY={build}/bin',
         f'-DCMAKE_LIBRARY_OUTPUT_DIRECTORY={build}/bin'])  # embed.S includes the helper from here
    run([ninja, '-C', build, 'injectrc'])
    shutil.copyfile(build / 'bin/injectrc', out)
    run([bin_dir / 'llvm-strip', '--strip-all', out])


def blobs(directory):
    files = {}
    for line in (ROOT / 'blobs/SHA256SUMS').read_text().splitlines():
        digest, name = line.split(None, 1)
        path = directory / name
        if not path.is_file():
            sys.exit(f'missing blob: {path}')
        data = path.read_bytes()
        if sha(data) != digest:
            sys.exit(f'blob checksum mismatch: {path}')
        files[name] = data
    return files


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--version', help='YYYY.MM.DD.N')
    ap.add_argument('--kmods', type=Path)
    ap.add_argument('--blobs', type=Path)
    ap.add_argument('--ndk', type=Path)
    ap.add_argument('--test-only', action='store_true')
    ap.add_argument('--skip-tests', action='store_true')
    args = ap.parse_args()
    if not args.skip_tests:
        host_tests()
    if args.test_only:
        return
    if not (args.version and args.kmods and args.blobs):
        ap.error('--version, --kmods and --blobs are required')
    y, m, d, n = args.version.split('.')
    code = f'{y}{m}{d}{int(n):02d}'
    if len(code) != 10 or not code.isdigit():
        ap.error('version must be YYYY.MM.DD.N')

    ndk = find_ndk(args.ndk)
    bin_dir = toolchain(ndk)
    work = OUT / 'build'
    bins = work / 'bin'
    bins.mkdir(parents=True, exist_ok=True)
    build_fw_select(bin_dir, bins / 'fw_select')
    build_xos_bridge(bin_dir, work, bins / 'xos_bridge')
    build_injectrc(ndk, bin_dir, work, bins / 'injectrc')

    files = blobs(args.blobs)
    for name in KMODS:
        files[f'kmod/{name}'] = (args.kmods / name).read_bytes()
    files['preinit/bin/fw_select'] = (bins / 'fw_select').read_bytes()
    files['bin/xos_bridge'] = (bins / 'xos_bridge').read_bytes()
    files['bin/injectrc'] = (bins / 'injectrc').read_bytes()
    for name in SCRIPTS:
        run(['/bin/sh', '-n', MODULE / name])
    for name in SCRIPTS + ['sepolicy.rule', 'xos.rc', 'preinit/preinit.conf']:
        files[name] = (MODULE / name).read_bytes()
    files['module.prop'] = ((MODULE / 'module.prop.in').read_text()
                            .replace('@VERSION@', args.version)
                            .replace('@VERSION_CODE@', code)).encode()

    package = OUT / f'MiAirDrop-{args.version}.zip'
    with zipfile.ZipFile(package, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in sorted(files.items()):
            entry = zipfile.ZipInfo(name)
            executable = name.endswith('.sh') or name.startswith(('bin/', 'preinit/bin/'))
            entry.external_attr = (0o100755 if executable else 0o100644) << 16
            entry.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(entry, data)
    print(f'{package}\n{sha(package.read_bytes())}  NDK {ndk.name}')
    for name in sorted(files):
        print(f'  {sha(files[name])[:12]}  {name}')


if __name__ == '__main__':
    main()
