#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the local OnePlus Open root disk using the same signed headers as CI."""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

DEVICE = Path(__file__).resolve().parents[1]
MIB = 1 << 20
GIB = 1 << 30


def check_layout(board, sizes, data_gib):
    spec = board['userdata']
    capacity = (spec['last_lba'] - spec['first_lba'] + 1) * spec['lba_bytes']
    if spec['partition'] != 'unixnu' or spec['lba_bytes'] != 4096 or data_gib <= 0:
        raise ValueError('Expected the dedicated unixnu partition and a positive Data size')
    total = MIB
    for size in sizes:
        for n in (size, ((size + 4095) // 4096) * 32):
            total += ((n + MIB - 1) // MIB) * MIB
    if total + (data_gib + 1) * GIB > capacity:
        raise ValueError('Root, Data and the 1 GiB log reserve do not fit')
    return total


def make_table(chunks, output, header):
    image = hashlib.sha256()
    table = hashlib.sha256()
    pending = b''
    length = 0
    for chunk in chunks:
        length += len(chunk)
        image.update(chunk)
        data = memoryview(pending + chunk)
        end = len(data) // 4096 * 4096
        block_hashes = b''.join(hashlib.sha256(data[i:i+4096]).digest()
                                for i in range(0, end, 4096))
        output.write(block_hashes)
        table.update(block_hashes)
        pending = bytes(data[end:])
    if pending:
        digest = hashlib.sha256(pending).digest()
        output.write(digest)
        table.update(digest)
    if (length != int.from_bytes(header[24:32], 'little') or
            image.digest() != header[56:88] or table.digest() != header[88:120]):
        raise ValueError('IPSW image or block table differs from the signed root header')
    return table.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, default=DEVICE.parent / 'UniXNU')
    parser.add_argument('--ipsw', type=Path, required=True)
    parser.add_argument('--data-gib', type=int, help='Match the Data size used by the boot build')
    args = parser.parse_args()
    if not args.ipsw.is_file():
        parser.error('Supply the local macOS 26C5035r IPSW')
    sys.path.insert(0, str(args.unixnu.resolve() / 'scripts'))
    from unixnu import userdata, root_policies
    from unixnu.cli import parser as cli_parser
    from unixnu.config import Context
    from unixnu.ipsw import Ipsw

    if sys.platform not in ('darwin', 'linux'):
        parser.error('Use a macOS or Linux build host')
    ctx = Context(cli_parser().parse_args(['build', 'userdata', '-D', str(DEVICE),
                                           '--os', 'macos-27', '--ipsw', str(args.ipsw.resolve())]))
    name = ctx.board['board']['os_profile']
    windows = ctx.board['userdata']['windows']
    if name != 'macos-27.3-26C5035r' or [w['name'] for w in windows] != ['OS', 'SystemOS', 'App']:
        raise ValueError('Unexpected macOS root profile')
    disk = Ipsw(ctx)
    inputs = [(w['name'], disk.disk_image(w['component'])) for w in windows]
    sizes = [userdata.image_size(image) for _, image in inputs]
    data_gib = ctx.board['payload']['runtime']['data_gib'] if args.data_gib is None else args.data_gib
    total = check_layout(ctx.board, sizes, data_gib)
    dest = ctx.work / 'unixnu'
    dest.mkdir(parents=True, exist_ok=True)
    final = dest / 'unixnu-root.img'
    summary = final.with_suffix('.json')
    if final.exists() or summary.exists():
        raise FileExistsError('Preserve or move the existing unixnu image and report first')
    with tempfile.TemporaryDirectory(dir=dest) as tmp:
        ctx.work = Path(tmp)
        ctx.args.object = []
        expected = {}
        anchors = set()
        for (window, image), size in zip(inputs, sizes):
            prefix = window.lower()
            root = ctx.board['root']
            expected[window] = root[prefix + '_image_sha256']
            policy = root_policies.validate(DEVICE / 'scripts/policies' / name / window,
                                            expected[window], root[prefix + '_volume_uuid'])
            anchors.add(policy['trusted-key.bin'])
            path = ctx.work / (window + '.vroot')
            with contextlib.closing(userdata.disk_blocks(image, size)) as chunks, path.open('wb') as out:
                expected[path.name] = make_table(chunks, out, policy['manifest.header.bin'])
            ctx.args.object.append(f'{path.name}={path}')
        if len(anchors) != 1:
            raise ValueError('Different root trust anchors')
        # The generic builder prints a flash command for Android userdata. Suppress
        # that advice and only publish the verified image for the dedicated disk.
        with open(os.devnull, 'w') as sink, contextlib.redirect_stdout(sink):
            image = userdata.build(ctx)
        report = json.loads(image.with_suffix('.json').read_text())
        actual = {e['name']: e['sha256'] for e in report['windows'] + report['objects']}
        if actual != expected or report['image_bytes'] != total:
            raise ValueError('Assembled image does not match verified inputs')
        report.pop('flash_command', None)
        report.update(partition='unixnu', data_gib=data_gib, profile=name)
        image.rename(final)
        summary.write_text(json.dumps(report, indent=2) + '\n')
        print(f'Local image: {final} ({total} bytes). No device operation performed.')


if __name__ == '__main__':
    main()
