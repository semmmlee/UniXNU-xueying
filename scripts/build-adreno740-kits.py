#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, UniXNU contributors. All rights reserved.
"""Link the SM8550 GMU, SMMU, PM4, and Adreno implementations with firmware images.

Embeds Qualcomm's shared SM8550 GMU/SQE firmware (verified against
scripts/data/adreno-inputs.json) and the OnePlus Open (xueying) TrustZone-signed
a740_zap.mbn (verified against scripts/data/xueying-gpu-inputs.json). The ZAP
binary stays outside Git and is supplied via XUEYING_GPU_ZAP or
.cache/firmware/xueying-gpu/qcom/sm8550/xueying/a740_zap.mbn.
"""
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path
from kernel_target import TRIPLE

ROOT = Path(__file__).resolve().parents[1]
c_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json').read_text().strip().rstrip(','))
cxx_recipe = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
out = ROOT / 'build/adreno740'
out.mkdir(parents=True, exist_ok=True)

sources = [ROOT / 'kits/Sm8550Platform' / name for name in ('ShengGmu.c', 'ShengGmuCommandDb.c')]
sources += [ROOT / 'kits/sheng/ShengGmuVotes.c']
sources += [ROOT / 'kits/AdrenoFirmware' / name for name in
            ('AdrenoHfi.c', 'AdrenoHfiStartup.c', 'AdrenoHfiVotes.c', 'AdrenoFirmware.c')]
sources += sorted(p for p in (ROOT / 'kits/ArmSmmu4K').glob('ArmSmmu4K*.c'))
sources += [ROOT / 'kits/AdrenoPM4/AdrenoPM4.c']

objects = []
trace_hash = hashlib.sha256()
for path in sorted((ROOT / "drivers/Adreno740").glob("Native*")):
    if path.is_file():
        trace_hash.update(path.name.encode())
        trace_hash.update(path.read_bytes())
trace_id = trace_hash.hexdigest()[:16]
(out / 'gpu-trace-build.json').write_text(json.dumps({
    'source_sha256': trace_hash.hexdigest(), 'trace_source_id': trace_id, 'target': TRIPLE,
}, indent=2) + '\n')

sources += sorted(p for p in (ROOT / 'drivers/Adreno740').glob('NativeAdreno*.cpp')
                  if p.name not in ('NativeAdrenoClient.cpp', 'NativeAdrenoService.cpp', 'NativeAdrenoAccelerator.cpp'))

for source in sources:
    recipe = c_recipe if source.suffix == '.c' else cxx_recipe
    obj = out / (source.stem + ('.kit.o' if source.suffix == '.c' else '.o'))
    command, i = [], 0
    while i < len(recipe['arguments']):
        value = recipe['arguments'][i]
        if value == recipe['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(obj)]
            i += 1
        elif value in ('-MF', '-MJ'):
            i += 1
        elif value == '-Xclang' and recipe['arguments'][i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W') and value not in ('-MD', '-MP'):
            command.append(value)
        i += 1
    command += [
        '-I', str(ROOT / 'kits/sheng'),
        '-I', str(ROOT / 'kits/Sm8550Platform'),
        '-I', str(ROOT / 'kits/AdrenoFirmware'),
        '-I', str(ROOT / 'build/sheng-gmu'),
        '-I', str(ROOT / 'build/sheng-gpu-smmu'),
        '-I', str(ROOT / 'kits/AdrenoPM4'),
        '-I', str(ROOT / 'kits/ArmSmmu4K'),
        '-I', str(ROOT / '.cache/xnu-work/osfmk'),
        '-DNATIVE_GPU_BUILD_ID=0x' + trace_id + 'ULL',
        '-I', str(ROOT / 'drivers/Adreno740'),
        '-I', str(ROOT / 'build/adreno740/include'),
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-Wno-incompatible-sysroot', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
    ]
    result = subprocess.run(command, cwd=recipe['directory'], capture_output=True, text=True)
    if result.returncode:
        sys.exit(str(source) + ':\n' + result.stderr[-2500:])
    objects.append(obj)

# Embed shared GMU/SQE firmware and OnePlus Open (xueying) TrustZone-signed ZAP shader.
pins = json.loads((ROOT / 'scripts/data/adreno-inputs.json').read_text())['firmware']['files']
local = ROOT / '.cache/firmware/sheng-gpu'
zap_key = 'qcom/sm8550/xueying/a740_zap.mbn'
zap_pin = json.loads((ROOT / 'scripts/data/xueying-gpu-inputs.json').read_text())['firmware']['files'][zap_key]


def find_zap_path():
    env_path = os.environ.get('XUEYING_GPU_ZAP')
    if env_path:
        p = Path(env_path).expanduser()
        if p.is_file():
            return p
    for candidate in (
        ROOT / '.cache/firmware/xueying-gpu' / zap_key,
        ROOT / '.cache/firmware/a740_zap.mbn',
    ):
        if candidate.is_file():
            return candidate
    return None


embedded = [
    ('_native_adreno_firmware_image', 'qcom/gmu_gen70200.bin'),
    ('_native_adreno_sqe_firmware_image', 'qcom/a740_sqe.fw'),
    ('_native_adreno_zap_image', zap_key),
]
assembly = ['.section __TEXT,__const']
for label, key in embedded:
    if key == zap_key:
        path = find_zap_path()
        if path is None:
            if os.environ.get('XUEYING_ALLOW_EMPTY_ZAP') == '1':
                print('WARNING: XUEYING_ALLOW_EMPTY_ZAP=1 and no a740_zap.mbn found; embedding empty ZAP image')
                assembly += ['.p2align 12', '.globl ' + label, label + ':', label + '_end:',
                             '.p2align 3', '.globl ' + label + '_size', label + '_size:', '.quad 0']
                continue
            sys.exit('Missing OnePlus Open a740_zap.mbn: set XUEYING_GPU_ZAP=/path/to/a740_zap.mbn')
        pin = zap_pin
    else:
        pin, path = pins[key], local / key
    blob = path.read_bytes() if path.is_file() else b''
    if len(blob) != pin['bytes'] or hashlib.sha256(blob).hexdigest() != pin['sha256']:
        sys.exit('firmware %s (%s) is missing or does not match its pin' % (key, path))
    assembly += [
        '.p2align 12', '.globl ' + label, label + ':',
        '.incbin ' + json.dumps(str(path.resolve())), label + '_end:',
        '.p2align 3', '.globl ' + label + '_size', label + '_size:',
        '.quad ' + label + '_end-' + label,
    ]
    print(f'Embedded {key}: {len(blob)} bytes (sha256 verified)')

(out / 'firmware.S').write_text('\n'.join(assembly) + '\n')
subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot', '-c', out / 'firmware.S',
                '-o', out / 'firmware.o'], check=True)
objects.append(out / 'firmware.o')

archive = out / 'libAdreno740.a'
subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
defined = subprocess.run(['xcrun', 'nm', '-g', archive], capture_output=True, text=True).stdout
definitions = {parts[-1] for line in defined.splitlines()
               if len(parts := line.split()) >= 3 and parts[-2] in ('T', 'S', 'D', 'B', 'C')}
missing = [s for s in ('_ShengGmuColdStart', '_ShengGmuBuildStartup',
                       '_ShengGmuCommandDbInputs', '_AdrenoFirmwarePlanGmu',
                       '_ArmSmmu4KAttachStreams', '_ArmSmmu4KBindMmio', '_AdrenoPM4Type7',
                       '_NativeAdrenoGmuContextBringup')
           if s not in definitions]
if missing:
    sys.exit('Required kit definitions absent: ' + ', '.join(missing))
print('PASS: %d kit objects archived with GMU/SQE/ZAP firmware and all 8 required definitions' % len(objects))
