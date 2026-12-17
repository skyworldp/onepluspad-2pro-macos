#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the manual pen control and Aqua Bluetooth companion."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys


def build(work):
    source = Path(__file__).resolve().parent
    root = work / 'install'
    sdk, cc, ld, signer = (os.environ[k] for k in ('SDK', 'CC', 'LD', 'SIGNER'))
    info = work / 'erhai-pend-info.plist'
    info.write_bytes(plistlib.dumps({
        'CFBundleIdentifier': 'org.erhai.pend',
        'CFBundleName': 'Erhai Pen',
        'NSBluetoothAlwaysUsageDescription': 'Connect to your stylus to enable writing when undocked.',
    }))
    for name, dest, identifier, flags, libs in (
        ('erhai-pen.c', 'bin', 'org.erhai.erhai-pen', ['-std=c11', '-D_DARWIN_C_SOURCE'], []),
        ('erhai-pend.mm', 'libexec', 'org.erhai.pend', ['-std=c++17', '-fobjc-arc', '-fblocks'],
         ['-sectcreate', '__TEXT', '__info_plist', info, '-framework', 'Foundation',
          '-framework', 'CoreBluetooth', '-lobjc', '-lc++']),
    ):
        obj = work / Path(name).with_suffix('.o')
        target = root / 'usr/local' / dest / Path(name).stem
        target.parent.mkdir(parents=True, exist_ok=True)
        # Same deployment target and SDK as userland/osk/build.py:21-24.
        subprocess.run([cc, '-target', 'arm64e-apple-macos14.0', '-isysroot', sdk,
                        '-Wall', '-Wextra', '-Werror', '-O2', *flags, '-c', source / name, '-o', obj], check=True)
        subprocess.run([ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
                        '-syslibroot', sdk, '-o', target, obj, *libs,
                        '-framework', 'CoreFoundation', '-framework', 'IOKit', '-lSystem'], check=True)
        subprocess.run([signer, 'sign', '--config-file', '/dev/null', '--binary-identifier',
                        identifier, target], check=True)
        target.chmod(0o755)
    launch = root / 'Library/LaunchAgents/org.erhai.pend.plist'
    launch.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / launch.name, launch)
    launch.chmod(0o644)


if __name__ == '__main__':
    build(Path(sys.argv[1]))
