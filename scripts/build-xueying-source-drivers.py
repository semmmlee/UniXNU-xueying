#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile OnePlus Open (xueying) HID input and GT9966 touch transport against pinned public headers.

Produces relocatable arm64e objects in build/sheng-source-drivers/:
  - NativeHidInput.o (from pinned UniXNU/ShengHidInput component)
  - TouchProbe.o, ButtonProbe.o, GoodixGt9966.o (from UniXNU-xueying/package)
  - GeniSpi.o (from pinned UniXNU/QcomGeniSpi component)

Intentionally excludes ShengNovatekTouch (NvtTouchCore.c) and Novatek firmware.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tomllib

ROOT = None


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def compile_command(record, source, output, includes, extra):
    arguments = record['arguments']
    command = [arguments[0], *includes]
    index = 1
    replaced = False
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
            replaced = True
        elif value == '-o':
            command.extend(['-o', str(output)])
            index += 1
        elif value in ('-MF', '-MT', '-MQ', '-MJ'):
            index += 1
        elif value in ('-MD', '-MMD', '-MP'):
            pass
        elif value == '-Xclang' and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    if not replaced:
        raise SystemExit('Kernel compilation record does not contain its source argument')
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter']
    if source.suffix != '.c':
        command += ['-Wno-c99-designator', '-Wno-reorder-init-list',
                    '-Wno-deprecated-enum-enum-conversion', '-Wno-unnecessary-virtual-specifier']
    command += ['-mgeneral-regs-only', '-MD', '-MF', str(output.with_suffix('.d')), *extra]
    return command


def nm(path, mode):
    return set(subprocess.check_output(['xcrun', 'nm', '-j', mode, str(path)], text=True).splitlines())


def stage_keyboard(original, out):
    # Keep the pinned component and IOHIDDevice ABI untouched. Only the
    # generated macOS copy consumes the board's bit 4 shortcut pulse.
    text = '#include "ButtonChord.h"\n' + original.read_text()
    anchor = '        native_hid_input_observed(4,result);'
    start = text.index('    static IOReturn buttonsAction(')
    end = text.index('    }', start)
    if text[start:end].count(anchor) != 1 or 'static IOReturn shortcutAction(' not in text:
        raise SystemExit('Unexpected NativeHidInput buttons/keyboard API')
    hook = '''
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        const unsigned phase = (uintptr_t(mask) >> 4) & 15u;
        if (phase && phase <= 4 && !self->touchOnly && !self->powerKeyOnly) {
            const OpenShortcut sc = OpenShortcut::report(phase);
            unsigned char keys[]={1,sc.mods,0,sc.key,0,0,0,0,0};
            auto *kb=IOBufferMemoryDescriptor::withBytes(keys,sizeof keys,kIODirectionNone);
            IOReturn rc=kb?self->submitReport(kb):kIOReturnNoMemory;
            OSSafeReleaseNULL(kb);
            IOLog("xueying accessibility phase=%u rc=%x\\n",phase,(unsigned)rc);
        }
#endif'''
    touch_anchor = '        touchEnabled=PE_parse_boot_argn("touch-hid",&touch,sizeof(touch)) && touch==1;'
    if text.count(touch_anchor) != 1:
        raise SystemExit('Unexpected NativeHidInput touch-hid anchor')
    touch_hook = '''#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        unsigned split=1;
        PE_parse_boot_argn("touch-split",&split,sizeof(split));
        touchEnabled=(split!=1) && PE_parse_boot_argn("touch-hid",&touch,sizeof(touch)) && touch==1;
#else
        touchEnabled=PE_parse_boot_argn("touch-hid",&touch,sizeof(touch)) && touch==1;
#endif'''
    patched = text[:start] + text[start:].replace(anchor, anchor + hook, 1)
    patched = patched.replace(touch_anchor, touch_hook, 1)
    copy = out / original.name
    copy.write_text(patched)
    return copy


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', required=True, type=Path, help='Prepared XNU build tree')
    parser.add_argument('--device', required=True, type=Path, help='UniXNU-xueying checkout')
    parser.add_argument('--profile', type=Path, help='OS profile.toml (default: os_profile of board.toml)')
    parser.add_argument('--storage-source', type=Path)
    parser.add_argument('--hid-source', type=Path)
    args = parser.parse_args()
    tree, device = args.tree.resolve(), args.device.resolve()
    global ROOT
    ROOT = Path(os.environ.get('UNIXNU_ROOT') or tree.parents[4]).resolve()
    if not (ROOT / 'scripts/kernel_target.py').is_file():
        parser.error(f'{ROOT}: not the UniXNU checkout of {tree}; set UNIXNU_ROOT')
    if args.profile is None:
        board = tomllib.loads((device / 'board.toml').read_text())
        args.profile = ROOT / 'profiles/os' / board['board']['os_profile'] / 'profile.toml'
    profile = tomllib.loads(args.profile.read_text())
    pins = {entry['name']: entry for entry in profile.get('source', [])}
    for family in ('IOStorageFamily', 'IOHIDFamily'):
        if not pins.get(family, {}).get('commit'):
            parser.error(f'{args.profile}: missing explicit {family} source pin')
    os_profile = profile['os']
    os.environ['UNIXNU_XNU_ARCH'] = os_profile['arch']
    os.environ['UNIXNU_IOS_VERSION'] = os_profile['ios_version']
    target = load_helper('source_driver_target', ROOT / 'scripts/kernel_target.py')
    storage_helper = load_helper('source_storage_headers', ROOT / 'scripts/prepare-storage-headers.py')
    storage = (args.storage_source or tree / 'refer/IOStorageFamily').resolve()
    hid = (args.hid_source or tree / 'refer/IOHIDFamily').resolve()
    storage_helper.pinned_source(hid, pins['IOHIDFamily']['commit'])
    storage_helper.pinned_source(storage, pins['IOStorageFamily']['commit'])

    recipe = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    record = json.loads(recipe.read_text().strip().rstrip(','))
    c_recipe = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'
    c_record = json.loads(c_recipe.read_text().strip().rstrip(','))
    target.check_object((Path(record['directory']) / 'IOPlatformExpert.cpo').read_bytes(), 'Kernel compilation recipe')
    target.check_object((Path(c_record['directory']) / 'startup.o').read_bytes(), 'Kernel C compilation recipe')

    out = tree / 'build/sheng-source-drivers'
    out.mkdir(parents=True, exist_ok=True)
    header_report = storage_helper.prepare(storage, pins['IOStorageFamily']['commit'], out / 'headers')
    include = out / 'headers/include'
    for source_dir, relative in ((hid / 'IOHIDFamily', 'IOKit/hid'),
                                 (hid / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
        destination = include / relative
        destination.mkdir(parents=True, exist_ok=True)
        for path in sorted(source_dir.glob('*.h')):
            shutil.copyfile(path, destination / path.name)
    sdk = Path(header_report['sdk'])
    sdk_kernel = sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'
    includes = ['-I', str(include), '-idirafter', str(sdk_kernel)]
    extra = ['-I', str(tree / '.cache/xnu-work/osfmk')]

    hid_cpp = tree / 'drivers/ShengHidInput/NativeHidInput.cpp'
    geni_spi_c = tree / 'drivers/QcomGeniSpi/GeniSpi.c'
    if not hid_cpp.is_file():
        raise SystemExit(f'Missing pinned ShengHidInput source: {hid_cpp}')
    if not geni_spi_c.is_file():
        raise SystemExit(f'Missing pinned QcomGeniSpi source: {geni_spi_c}')

    hid_source = stage_keyboard(hid_cpp, out) if os_profile.get('target') == 'macosx' else hid_cpp
    components = {
        'ShengHidInput': [(hid_source, ['-DNATIVE_HID_SOURCE_API=1', '-I', str(hid_cpp.parent), '-I', str(device / 'package')])],
        'ShengInputTransport': [
            (device / 'package/TouchProbe.cpp', ['-I', str(geni_spi_c.parent), '-I', str(device / 'package')]),
            (device / 'package/ButtonProbe.cpp', ['-I', str(device / 'package')]),
            (geni_spi_c, []),
            (device / 'package/GoodixGt9966.c', ['-I', str(device / 'package')]),
        ],
    }

    entries = {}
    for component, sources in components.items():
        objects, details = [], []
        archive = out / ('lib' + component + '.a')
        archive.unlink(missing_ok=True)
        for source, flags in sources:
            output = out / (source.stem + '.o')
            output.unlink(missing_ok=True)
            source_record = c_record if source.suffix == '.c' else record
            command = compile_command(source_record, source, output, includes, extra + flags)
            (out / (source.stem + '.command.json')).write_text(json.dumps(command, indent=2) + '\n')
            result = subprocess.run(command, cwd=source_record['directory'], text=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            (out / (source.stem + '.log')).write_text(result.stdout)
            if result.returncode:
                raise SystemExit(f'{source.name}: compile failed\n{result.stdout[-5000:]}')
            target.check_object(output.read_bytes(), source.name)
            dependencies = {}
            deptext = output.with_suffix('.d').read_text().replace('\\\n', '')
            for name in shlex.split(deptext.split(':', 1)[1]):
                path = Path(name)
                if not path.is_absolute():
                    path = Path(source_record['directory']) / path
                dependencies[str(path.resolve())] = sha(path)
            (out / (source.stem + '.inputs.json')).write_text(json.dumps(dependencies, indent=2) + '\n')
            details.append(dict(source=str(source), source_sha256=sha(source), object=str(output),
                                object_sha256=sha(output), undefined_symbols=sorted(nm(output, '-u')),
                                warnings=sum('warning:' in line for line in result.stdout.splitlines())))
            objects.append(output)
        subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *map(str, objects)], check=True)
        entries[component] = dict(archive=str(archive), archive_sha256=sha(archive), objects=details)
        print(f'PASS: {component}: {target.TRIPLE} relocatable objects')

    manifest = out / 'xueying-input-report.json'
    manifest.write_text(json.dumps(dict(
        profile=str(args.profile.resolve()),
        profile_sha256=sha(args.profile),
        target=target.TRIPLE,
        sdk=str(sdk),
        components=entries,
        touch_driver='GoodixGt9966',
        compile_pass=True,
    ), indent=2) + '\n')
    print(f'Compile audit: {manifest}')


if __name__ == '__main__':
    main()
