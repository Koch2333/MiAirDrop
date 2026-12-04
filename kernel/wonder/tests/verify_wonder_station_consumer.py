#!/usr/bin/env python3
"""Test actual station command/work functions with a provider and netlink shim."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

from verify_wonder_xiaomi import function

ROOT = Path(__file__).resolve().parents[3]
SRC = ROOT / 'kernel/wonder'
OUT = ROOT / 'out/host-tests/station'
WORK = ROOT / 'out/host-tests/station/work'


def declaration(text, name):
    start = text.index(name + ' {')
    end = text.index('\n};', start) + 3
    return text[start:end] + '\n'


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    header = (SRC / 'wondertap_abi.h').read_text()
    abi = ''.join(declaration(header, name) for name in [
        'enum wondertap_station_capability', 'enum wondertap_station_action',
        'struct wondertap_station_info'])
    ven = (SRC / 'wonder_ven_cmd.h').read_text()
    pos = ven.index('WONDER_VEN_ATTR_STA_INFO_UNSPEC')
    start = ven.rfind('enum ', 0, pos)
    abi += declaration(ven, ven[start:ven.index(' {', start)])
    (WORK / 'station_abi.inc').write_text(abi)
    (WORK / 'station_work.inc').write_text(declaration(
        (SRC / 'wondertap_internal.h').read_text(), 'struct wonder_sta_update_work'))
    mac = (SRC / 'mac80211.c').read_text()
    funcs = ''.join(function(mac, name) for name in [
        'wonder_sta_update_worker', 'wonder_update_station_state',
        'wonder_sta_add', 'wonder_sta_remove'])
    funcs += function((SRC / 'nl80211_ven_cmd.c').read_text(),
                      'wonder_vendor_cmd_set_station_info')
    (WORK / 'station_functions.inc').write_text(funcs)
    command = [shutil.which('clang'), '-std=c11', '-O1', '-g', '-fsanitize=address,undefined',
               '-fno-omit-frame-pointer', '-I' + str(WORK),
               str(SRC / 'tests/test_station.c'), '-o', str(WORK / 'test_station')]
    built = subprocess.run(command, capture_output=True)
    (OUT / 'consumer_compile.stdout').write_bytes(built.stdout)
    (OUT / 'consumer_compile.stderr').write_bytes(built.stderr)
    built.check_returncode()
    result = subprocess.run([str(WORK / 'test_station')], capture_output=True)
    (OUT / 'consumer_host.stdout').write_bytes(result.stdout)
    (OUT / 'consumer_host.stderr').write_bytes(result.stderr)
    inputs = [SRC / 'mac80211.c', SRC / 'nl80211_ven_cmd.c', SRC / 'wondertap_abi.h',
              SRC / 'wondertap_internal.h', SRC / 'wonder_ven_cmd.h',
              SRC / 'tests/test_station.c', Path(__file__)]
    record = dict(status='PASS' if not result.returncode else 'FAILED', command=command,
                  compiler_version=subprocess.check_output([command[0], '--version']).decode(),
                  returncode=result.returncode, phone_operations=False,
                  source_sha256={str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                                 for p in inputs},
                  functions_sha256=hashlib.sha256(funcs.encode()).hexdigest(),
                  scope='Actual C functions with host shims; asynchronous worker return is logged, not delivered to mac80211',
                  output=result.stdout.decode())
    (OUT / 'consumer_host_verification.json').write_text(json.dumps(record, indent=2) + '\n')
    print(result.stdout.decode(), end='')
    result.check_returncode()


if __name__ == '__main__':
    main()
