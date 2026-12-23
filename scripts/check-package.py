#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-platform, read-only checks for the Open macOS build."""
import argparse
import json
from pathlib import Path
import runpy
import sys
import tomllib
from types import SimpleNamespace

DEVICE = Path(__file__).resolve().parents[1]


def read(path):
    return tomllib.loads(path.read_text(encoding='utf-8'))


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, default=DEVICE.parent / 'UniXNU')
    core = parser.parse_args().unixnu.resolve()
    sys.path.insert(0, str(core / 'scripts'))
    from unixnu import kernel, root_policies
    board = read(DEVICE / 'board.toml')
    name = board['board']['os_profile']
    profile = read(core / 'profiles/os' / name / 'profile.toml')
    require(name == 'macos-27.3-26C5035r' and profile['os']['arch'] == 'arm64e', 'Unexpected profile')
    require(board['board']['kit'] == 'sheng', 'ShengUfs expects the device package at kits/sheng')
    require(board['bootimg'].get('max_image_bytes') == 192 << 20, 'Invalid boot image size limit')
    require('max_image_bytes' not in board['bootimg']['image'], 'Misplaced image limit')
    require('#define SHENG_UFS_ROOT_PARTITION "unixnu"' in
            (DEVICE / 'drivers/ShengUfs/RootLayout.h').read_text(), 'Unexpected UFS target')
    for source in ('BootLog.c BootReset.c BootProcessProbe.c BootUiTraceProbe.c BootProcessWorker.c '
                   'BootWatchdogPolicy.c BootDiagExport.c WifiFirmware.c BluetoothFirmware.c '
                   'SourceStorage.cpp SourceRootPolicies.cpp SourceRootBinding.cpp BootLatencyTrace.c '
                   'LegacyDisplayProbe.cpp KeyStoreProbe.cpp SoftwareAesProbe.cpp '
                   'FairPlayIdentity.cpp FairPlayIdentity.h ShengEthernet.cpp WifiAwdlIoucRing.h '
                   'UsbProbe.cpp QcomRpmh.c QcomRpmh.h AppsSmmuLock.h').split():
        require((DEVICE / 'package' / source).is_file(), f'Missing package input {source}')
    for rel in ('drivers/QcomDwc3/QcomDwc3.cpp', 'drivers/QcomDwc3/QcomEusb2Phy.h',
                'scripts/legacy-display-26C5035r.json', 'scripts/software-aes-26C5035r.json',
                'scripts/net-ether-26C5035r.json', 'scripts/usb-xdci-26C5035r.json',
                'scripts/usb-xhci-26C5035r.json'):
        require((DEVICE / rel).is_file(), f'Missing Wave-1 input {rel}')
    defconfig = (DEVICE / 'configs/xueying_macos_defconfig').read_text(encoding='utf-8')
    require('CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y' in defconfig, 'CONFIG_XNU_NATIVE_LEGACY_DISPLAY must be y')
    cmdline = ' '.join(board['payload']['kernel_args'])
    require(len(cmdline) <= 1000, f'kernel_args exceeds 1000 bytes ({len(cmdline)})')
    catalog = {c['id']: c for c in read(core / 'components.toml')['component']}
    selected = {}

    def add(key):
        if key not in selected:
            selected[key] = catalog[key]
            for dep in selected[key].get('dependencies', []):
                add(dep)

    for key in board['components']['include']:
        add(key)
    ctx = SimpleNamespace(schema_version=2, board=board, component_specs=list(selected.values()))
    plan = kernel.archive_plan(ctx)
    steps = [entry['id'] if kind == 'component' else entry for kind, entry in plan]
    for kind, entry in plan:
        script = entry['build'][0] if kind == 'component' else entry.split()[0]
        require(any((base / 'scripts' / script).is_file() for base in (DEVICE, core)),
                f'Missing archive recipe {script}')
    require(steps.index('Adreno740') < steps.index('build-adreno740-kits.py') <
            steps.index('build-adreno740-accelerator.py'), 'Adreno archive order is invalid')
    require('build-gop-legacy-display-27.py' in steps, 'Missing build-gop-legacy-display-27.py step')
    anchors, sizes = set(), []
    for window in profile['userdata']['windows']:
        key = window['name'].lower()
        files = root_policies.validate(DEVICE / 'scripts/policies' / name / window['name'],
                                       profile['root'][key + '_image_sha256'],
                                       profile['root'][key + '_volume_uuid'])
        anchors.add(files['trusted-key.bin'])
        sizes.append(json.loads(files['verification.json'])['image_bytes'])
    require(len(anchors) == 1 and len(sizes) == 3, 'Expected three windows with one owner')
    layout = runpy.run_path(str(DEVICE / 'scripts/build-root-storage.py'))['check_layout']
    total = layout(board, sizes, board['payload']['runtime']['data_gib'])
    print(f'PASS: {len(steps)} archive steps, 24 package sources, cmdline {len(cmdline)}B, 3 policies, root bytes {total}')


if __name__ == '__main__':
    main()
