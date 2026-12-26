#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Bind Wave-2 owned drivers for OnePlus Open (xueying) on macOS 27.3 (26C5035r).

Builds and archives into build/native-legacy-display/libNativeLegacyDisplay.late.a:
  - NativeLegacyDisplay + NativeGOPPresenter (GopFramebuffer, GOP/GPU hand-off desktop)
  - NativeKeyStoreEvents (AppleKeyStoreState)
  - NativeAES + FairPlayIdentity (SoftwareAES, unblocks AppleImage4 expert lock)
  - ShengEthernet (en0 IOEthernetController, unblocks clocksyncd/WindowServer)
  - CpuFreqProbe + ThermalProbe + ThermalLevel + BoardClock (SM8550 8-core EPSS scaling)
  - GpuMemoryPool + GpuPowerProbe (Adreno 740 GMU/SQE/ZAP/NativeMetal bring-up)
  - WifiProbe + WifiNet + WifiAwdl + Ath12kWifi (WCN7850 Wi-Fi 6E)
  - BluetoothProbe + QcaBluetooth (WCN7850 Bluetooth 5.3 + Sm8550Gcc.c)
  - QcomDwc3 (OnePlus Open safe USB 2.0 HS host/device controller + UsbProbe)

Intentionally excludes Xiaomi-specific DPU scanout, panel power, CS35L43 audio,
Nanosic keyboard, Novatek touch, FPC1020 fingerprint, camera, and Iris.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from kernel_target import ARCH, IOS_VERSION, TRIPLE

_parser = argparse.ArgumentParser(add_help=False)
_parser.add_argument('--pagesize', default=os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
_cli_args, _ = _parser.parse_known_args()
PAGE_SIZE = int(_cli_args.pagesize)
if PAGE_SIZE not in (4096, 16384):
    raise SystemExit(f'Unsupported --pagesize {PAGE_SIZE} (expected 4096 or 16384)')

BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '26C5035r'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or BUILD != '26C5035r' or not MACOS:
    raise SystemExit('xueying build-gop-legacy-display-27.py supports arm64e macOS 27.3 (26C5035r) only.')

ROOT = Path(__file__).resolve().parents[1]
DEVICE = Path(os.environ.get('UNIXNU_DEVICE_DIR') or ROOT)
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
KITS = ROOT / 'kits/sheng'
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))

ABI_PATH = Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')
abi = json.loads(ABI_PATH.read_text())
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R, N = abi['display'], abi['request'], abi.get('notify', {})


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    """[(symbol, signed word)] of the first count entries of vtable name (authenticated pointer relocations)."""
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


# --- 1. NativeLegacyDisplay (IOMobileFramebufferLegacy subclass) ---
DEFAULT_PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    'create_default_fb_surface': 'void create_default_fb_surface()',
    'protectionBits': 'uint64_t protectionBits()',
}
PROTOTYPES = abi.get('prototypes', DEFAULT_PROTOTYPES)
by_slot = {slot: name for name, slot in abi['methods'].items()}
PURE_TARGET = int(abi['pure_target'], 16)
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
MACOS_CONSTANTS = (
    '#define NATIVE_LEGACY_MACOS 1\n'
    f"static constexpr unsigned kLegacyCurrentSwap={D['current']};\n"
    f"static constexpr unsigned kRequestDropReasons={R.get('drop_reasons', 0)},kRequestSwapInfoA={R.get('swap_info_a', 0)},kRequestSwapInfoB={R.get('swap_info_b', 0)};\n"
    f"static constexpr unsigned kLegacySwapInfoTime={D.get('swap_info_time', 0)},kLegacySwapInfoHeld={D.get('swap_info_held', 0)};\n"
    f"static constexpr unsigned kNotifyAsyncReference={N.get('async_reference', 0)},kNotifyMask={N.get('mask', 0)},kNotifyLastTime={N.get('last_time', 0)};\n"
)
PROTECTION_DEFINE = '#define NATIVE_LEGACY_PROTECTION_BITS 1\n' if 'protectionBits' in abi['methods'] else ''
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated from {ABI_PATH.name}. Each original slot carries its original PAC diversity.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
{PROTECTION_DEFINE}{MACOS_CONSTANTS}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')

obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
legacy_family = range(*(int(x, 16) for x in abi['family_text']))
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in legacy_family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    if name in DATA:
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'original-bindings.S').write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-bindings.S', '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))


def compile_cpp(src, dst, extra=()):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json', extra=()):
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(KITS), *extra]
    run(cmd, cwd=rc['directory'])


source = KITS / 'LegacyDisplayProbe.cpp'
compile_cpp(source, OUT / 'LegacyDisplayProbe.o')

support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py for OnePlus Open (xueying) macOS 27.3.
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+16383)&~uint64_t(16383);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("sheng-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("sheng-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
extern "C" {
char boot_progress_ext[8][48];
int boot_progress_prepare_scanout(void) {return 1;}
void boot_progress_cancel_scanout(void) {}
void boot_progress_stage(const char *) {}
int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
// Static XNU cannot leave weak_import symbols unresolved. Weak fallbacks for optional
// providers not linked in Wave 2; strong definitions in XNU/drivers automatically win.
#define XUEYING_OPT __attribute__((weak, visibility("hidden")))
XUEYING_OPT int sheng_dpu_vblank_register(void (*)(void *), void *) {return -1;}
XUEYING_OPT void sheng_dpu_vblank_arm(bool) {}
XUEYING_OPT uint64_t sheng_dpu_vblank_last_abs(void) {return 0;}
XUEYING_OPT bool native_dpu_ubwc_ready(void) {return false;}
XUEYING_OPT void native_dpu_set_scanout_slot(unsigned, uint64_t) {}
XUEYING_OPT bool native_dpu_retain_ubwc_companion(uint64_t, IOMemoryDescriptor **, uint32_t *, uint32_t *, uint32_t *, uint32_t *) {return false;}
XUEYING_OPT bool native_dpu_ubwc_companion_matches(uint64_t, const IOMemoryDescriptor *, bool) {return false;}
XUEYING_OPT void sheng_display_standby_wait_awake(void) {}
XUEYING_OPT volatile uint32_t native_keyboard_lid_closed;
XUEYING_OPT volatile uint32_t native_legacy_panel_off;
XUEYING_OPT volatile uint32_t sheng_system_sleeping;
XUEYING_OPT volatile int32_t native_keyboard_hid_stats[6];
XUEYING_OPT volatile int32_t native_battery_stats[16];
XUEYING_OPT volatile int32_t native_charger_stats[16];
XUEYING_OPT volatile uint32_t sheng_sched_low_power;
XUEYING_OPT int sheng_edge_prime_cpu;
XUEYING_OPT uint32_t sheng_sched_cpu_running_role(int) {return 0;}
XUEYING_OPT void sched_perfcontrol_update_recommended_cores(uint32_t) {}
XUEYING_OPT void armcpu_psci_set_parked_mask(uint32_t) {}
XUEYING_OPT int armcpu_spi_park_to_boot(int) {return 0;}
XUEYING_OPT volatile uint32_t armcpu_cpu_init_completed;
XUEYING_OPT uint32_t ml_outside_memory_pages;
XUEYING_OPT void armdt_platform_clock_register(int (*)(uint64_t *), void (*)(uint64_t)) {}
XUEYING_OPT int nw_wifi_m3_request(int) {return 0;}
XUEYING_OPT int nw_wifi_m3_state(void) {return 0;}
XUEYING_OPT bool native_adreno_preempt_stats(uint32_t *) {return false;}
XUEYING_OPT uint32_t native_adreno_submit_count(void) {return 0;}
XUEYING_OPT volatile uint32_t native_adreno_method_stats[22][4];
XUEYING_OPT volatile uint32_t native_ufs_extra_stream;
XUEYING_OPT uint8_t *native_ufs_extra_va;
XUEYING_OPT volatile uint32_t native_ufs_extra_uncached;
XUEYING_OPT int native_ufs_extra_fault(uint32_t *) {return -1;}
XUEYING_OPT volatile uint32_t native_ufs_extra_atos[8];
XUEYING_OPT volatile uint32_t native_ufs_extra_iova;
XUEYING_OPT volatile uint32_t native_ufs_extra_bytes;
#undef XUEYING_OPT
}
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')

# --- 2. AppleKeyStoreState & NativeGOPPresenter ---
keystore_source = KITS / 'KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o', ('-I', str(ROOT / 'drivers/AppleKeyStoreState')))
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])

print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])

# --- 2b. HID Input, Goodix GT9966 Touch, and Physical Buttons (Wave 3) ---
# Build NativeHidInput (pinned ShengHidInput component) + TouchProbe + ButtonProbe + GeniSpi + GoodixGt9966
# against the public IOHIDFamily headers and bind IOHIDDevice against hid-device-26C5035r.json.
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or (ROOT / 'kits/sheng').resolve().parent)
print(run(['python3', ROOT / 'scripts/build-xueying-source-drivers.py', '--tree', ROOT, '--device', DEVICE], text=True), end='')
SRC = ROOT / 'build/sheng-source-drivers'
hid_abi = json.loads(Path(__file__).resolve().with_name(f'hid-device-{BUILD}.json').read_text())
require(hid_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'HID fixture of the same collection')
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
hid_pure = {i for i, (t, _) in enumerate(hid_slots) if t == PURE_TARGET}
hid_raw = (SRC / 'NativeHidInput.o').read_bytes()
hid_found = object_symbols(hid_raw)
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
hid_by_diversity = {}
for i, (_, d) in enumerate(hid_slots):
    hid_by_diversity.setdefault(d, []).append(i)
hid_vtables = [n for n, _, k in hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
hid_slot_of = {}
for vt_name in hid_vtables:
    for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
        if entry and '11IOHIDDevice' in entry[0]:
            require(hid_slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot in every owned vtable')
for name in sorted({n for n, _, k in hid_found if k == 1 and '11IOHIDDevice' in n} - set(hid_bindings)):
    if name in hid_slot_of:
        slot = hid_slot_of[name]
    else:
        matches = hid_by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: one original IOHIDDevice slot with its discriminator')
        slot = matches[0]
    require(slot not in hid_pure, f'{name}: not an abstract original slot')
    hid_bindings[name] = hid_slots[slot][0] + slide
for vt_name in hid_vtables:
    entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
    require(all(entries), f'{vt_name}: at least the {len(hid_slots)} IOHIDDevice entries')
    for i, (name, word) in enumerate(entries):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                f'{vt_name} slot {i} ({name}) signed with the original diversity {hid_slots[i][1]:#x}')
        if '11IOHIDDevice' in name:
            require(hid_bindings.get(name) == hid_slots[i][0] + slide, f'{vt_name} slot {i} ({name}) is the original entry')
HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
     SRC / 'NativeHidInput.o', hid_late])
compile_cpp(KITS / 'HidInputProbe.cpp', OUT / 'HidInputProbe.o')
input_objects = [hid_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', OUT / 'HidInputProbe.o'] + \
    [SRC / (stem + '.o') for stem in ('TouchProbe', 'ButtonProbe', 'GeniSpi', 'GoodixGt9966')]
print(f'HID: {len(hid_bindings)} original IOHIDDevice bindings, vtables {hid_vtables} match the original diversities')

# --- 3. Wave-2/3 board drivers (CPUFreq, Thermal, BoardClock, GPU, Wi-Fi, BT) ---
board_dir = OUT / 'board'
board_dir.mkdir(exist_ok=True)
board_objects = list(input_objects)

WIFI = Path(os.environ.get('ATH12K_WIFI_DIR') or ROOT / 'drivers/Ath12kWifi')
require((WIFI / 'include/nw_abi.h').exists(), 'Ath12kWifi module directory (drivers/Ath12kWifi)')
BLUETOOTH = Path(os.environ.get('QCA_BLUETOOTH_DIR') or ROOT / 'drivers/QcaBluetooth')
require((BLUETOOTH / 'include/qbt.h').exists(), 'QcaBluetooth module directory (drivers/QcaBluetooth)')
soc = ROOT / 'kits/Sm8550Platform'

dpu9_extra = ('-I', str(ROOT / 'drivers/GopFramebuffer'), '-I', str(ROOT / 'kits/Sm8550Platform'))
for stem, extra in [
    ('AdspProbe', ()),
    ('Wave4', ()),
    ('ShengDp', ('-Oz',)),
    ('ShengDpu9Backend', dpu9_extra),
    ('OpenDpuVblank', ()),
    ('ShengFastRpc', ('-Oz',)),
    ('ShengPowerPolicy', ()),
    ('BacklightProbe', ()),
    ('OpenPanel', ()),
    ('XueyingAudioProbe', ()),
    ('CpuFreqProbe', ()),
    ('ThermalProbe', ()),
    ('BoardClock', ()),
    ('GpuMemoryPool', ()),
    ('WifiProbe', ('-I', str(WIFI / 'include'))),
    ('WifiAwdl', ('-I', str(WIFI / 'include'))),
    ('BluetoothProbe', ('-I', str(BLUETOOTH / 'include'), '-I', str(soc))),
    ('GpuPowerProbe', tuple(x for d in ('drivers/Adreno740', 'kits/ArmSmmu4K', 'kits/AdrenoFirmware', 'kits/AdrenoPM4', 'kits/Sm8550Platform')
                            for x in ('-I', str(ROOT / d)))),
]:
    compile_cpp(KITS / (stem + '.cpp'), board_dir / (stem + '.o'), extra)
    board_objects.append(board_dir / (stem + '.o'))

for stem, extra in [
    ('WifiNet', ('-I', str(WIFI / 'include'))),
    ('Wave4Battery', ()),
    ('ThermalLevel', ()),
    ('AppleARMBacklight', ()),
    ('ShengAudioService', ()),
]:
    compile_cpp(KITS / (stem + '.cpp'), board_dir / (stem + '.o'), extra)
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', f'--globalize-symbol=__GLOBAL__sub_I_{stem}.cpp',
         board_dir / (stem + '.o'), board_dir / (stem + '.late.o')])
    board_objects.append(board_dir / (stem + '.late.o'))

compile_c(KITS / 'AdspFirmware.c', board_dir / 'AdspFirmware.o', 'bsd/DEVELOPMENT/kern_exec.o.json')
board_objects.append(board_dir / 'AdspFirmware.o')
for stem in ('GeniI2c', 'QcomSmem', 'QcomSmp2p', 'QcomQmp', 'QcomGlink', 'QcomRpmh', 'ShengScm', 'QcomMdt', 'FatVolume', 'MhiBoot', 'ShengGpr', 'XueyingAudioReach', 'QcomQrtr', 'ShengQrtr', 'ShengAls', 'ShengTftp'):
    c_extra = ('-Oz',) if stem in ('ShengAls', 'ShengTftp') else ()
    compile_c(KITS / (stem + '.c'), board_dir / (stem + '.o'), extra=c_extra) if c_extra else compile_c(KITS / (stem + '.c'), board_dir / (stem + '.o'))
    board_objects.append(board_dir / (stem + '.o'))

# --- 3b. Video (QcomIris VPU30 + VideoToolbox paravirtualized codec host) ---
IRIS = Path(os.environ.get('QCOM_IRIS_DIR') or
            (ROOT / 'drivers/QcomIris' if (ROOT / 'drivers/QcomIris').is_dir() else DEVICE / 'drivers/QcomIris'))
require((IRIS / 'include/QcomIrisDevice.h').exists() and (IRIS / 'kernel/VtParavirt.cpp').exists(),
        'QcomIris module directory (drivers/QcomIris)')
IRIS_OUT = board_dir / 'qcom-iris'
IRIS_OUT.mkdir(parents=True, exist_ok=True)
board_objects += [Path(line.split(' ', 1)[1]) for line in run(
    ['python3', ROOT / 'scripts/build-qcom-iris.py', IRIS, IRIS_OUT / 'c', '--tree', ROOT], text=True).splitlines()
    if line.startswith('OBJ ')]
for stem in ('Sm8550VideoCc', 'Sm8550AppsSmmu'):
    compile_c(ROOT / 'kits/Sm8550Platform' / (stem + '.c'), IRIS_OUT / (stem + '.o'))
    board_objects.append(IRIS_OUT / (stem + '.o'))
iris_flags = ('-I', str(IRIS / 'include'), '-I', str(IRIS / 'kernel'), '-I', str(IRIS / 'shim'),
              '-I', str(IRIS / 'deps/linux/drivers/media/platform/qcom/iris'),
              '-I', str(ROOT / 'kits/Sm8550Platform'), '-I', str(ROOT / 'kits/ArmSmmu4K'))
for src in (KITS / 'VideoProbe.cpp', KITS / 'VideoToolboxProbe.cpp',
            IRIS / 'kernel/IrisMedia.cpp', IRIS / 'kernel/VtHost.cpp', IRIS / 'kernel/VtParavirt.cpp'):
    compile_cpp(src, IRIS_OUT / (src.stem + '.o'), iris_flags + ('-Os',))
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_VtParavirt.cpp',
     IRIS_OUT / 'VtParavirt.o', IRIS_OUT / 'VtParavirt.late.o'])
board_objects += [IRIS_OUT / 'VideoProbe.o', IRIS_OUT / 'VideoToolboxProbe.o',
                  IRIS_OUT / 'IrisMedia.o', IRIS_OUT / 'VtHost.o', IRIS_OUT / 'VtParavirt.late.o']
print('Video: QcomIris decoder device and VideoToolbox host wired')

board_objects += [Path(line.split(' ', 1)[1]) for line in run(
    ['python3', ROOT / 'scripts/build-ath12k-wifi.py', WIFI, board_dir / 'ath12k-wifi'], text=True).splitlines()
    if line.startswith('OBJ ')]
# build-qca-bluetooth.py compiles kits/Sm8550Platform/Sm8550Gcc.c as well (do not compile it separately).
board_objects += [Path(line.split(' ', 1)[1]) for line in run(
    ['python3', ROOT / 'scripts/build-qca-bluetooth.py', BLUETOOTH, board_dir / 'qca-bluetooth', '--tree', ROOT],
    text=True).splitlines() if line.startswith('OBJ ')]

# --- 4. USB (OnePlus Open safe QcomDwc3 + UsbProbe) ---
USB = ROOT / 'drivers/QcomDwc3'
require((USB / 'QcomDwc3.cpp').is_file(), 'QcomDwc3 module directory (drivers/QcomDwc3)')
USB_OUT = board_dir / 'qcom-dwc3'
USB_OUT.mkdir(parents=True, exist_ok=True)

usb_abi = json.loads(Path(__file__).resolve().with_name(f'usb-xdci-{BUILD}.json').read_text())
usb_slots = [(int(t, 16), int(d, 16)) for t, d in usb_abi['slots']]
usb_methods = {int(k): v for k, v in usb_abi['methods'].items()}
usb_pure = {i for i, (t, _) in enumerate(usb_slots) if t == PURE_TARGET}
usb_names = ({int(k): v for k, v in usb_abi['macros'].items()} if 'macros' in usb_abi else
             {179: 'XDCI_KEEP_CONFIGURATIONS', 227: 'XDCI_DESIRED_POWER', 267: 'XDCI_TRANSPORT_ACTIVE', 268: 'XDCI_POWER_ON',
              269: 'XDCI_POWER_OFF', 270: 'XDCI_PARAMETERS', 275: 'XDCI_CONTROLLER_RESET', 277: 'XDCI_PERIODIC_USAGE',
              278: 'XDCI_PERIODIC_SET'})
usb_header = '// Generated from the reviewed AppleUSBXDCI fixture; opaque private storage only.\n#pragma once\n#include <IOKit/IOService.h>\n'
for slot, macro in usb_names.items():
    usb_header += f'#define {macro} {usb_methods[slot]["name"]}\n'
usb_header += f'''class AppleUSBXDCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXDCI)
 unsigned char originalPrivate[{usb_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool terminate(IOOptionBits options=0) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
for i in range(usb_abi.get('base_slots', 168), len(usb_slots)):
    m = usb_methods[i]
    suffix = '=0' if i in usb_pure else ''
    usb_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]}){suffix};\n'
usb_header += f'}};\nstatic_assert(sizeof(AppleUSBXDCI)=={usb_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXdciABI.h').write_text(usb_header)

xhci_abi = json.loads(Path(__file__).resolve().with_name(f'usb-xhci-{BUILD}.json').read_text())
xhci_slots = [(int(t, 16), int(d, 16)) for t, d in xhci_abi['slots']]
xhci_methods = {int(k): v for k, v in xhci_abi['methods'].items()}
xhci_names = ({int(k): v for k, v in xhci_abi['macros'].items()} if 'macros' in xhci_abi else
              {188: 'XHCI_DESIRED_POWER', 315: 'XHCI_READ64', 317: 'XHCI_WRITE64'})
# QcomDwc3 services the secondary interrupters itself when the layout names these methods.
xhci_has_intr_hooks = {'isochronousInterrupt', 'ioInterrupt', 'ringDoorbell'} <= {m['name'] for m in xhci_methods.values()}
xhci_header = '// Generated from the reviewed AppleUSBXHCI fixture; opaque private storage only.\n#pragma once\n#include <IOKit/IOService.h>\nclass IOInterruptEventSource;\n'
if xhci_has_intr_hooks:
    xhci_header += '#define QCOM_DWC3_HAS_XHCI_INTR_HOOKS 1\n'
for slot, macro in xhci_names.items():
    xhci_header += f'#define {macro} {xhci_methods[slot]["name"]}\n'
xhci_header += f'''class AppleUSBXHCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXHCI)
 unsigned char originalPrivate[{xhci_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool didTerminate(IOService *,IOOptionBits,bool *) override;
 void systemWillShutdown(IOOptionBits) override;
 void registerService(IOOptionBits options=0) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool open(IOService *,IOOptionBits options=0,void *arg=nullptr) override;
 void close(IOService *,IOOptionBits options=0) override;
 bool handleOpen(IOService *,IOOptionBits,void *) override;
 void handleClose(IOService *,IOOptionBits) override;
 bool handleIsOpen(const IOService *) const override;
 bool terminate(IOOptionBits options=0) override;
 bool matchPropertyTable(OSDictionary *,SInt32 *) override;
 bool attach(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn message(UInt32,IOService *,void *arg=nullptr) override;
 void PMstop() override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
for i in range(xhci_abi.get('base_slots', 168), len(xhci_slots)):
    m = xhci_methods[i]
    xhci_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]});\n'
xhci_header += f'}};\nstatic_assert(sizeof(AppleUSBXHCI)=={xhci_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXhciABI.h').write_text(xhci_header)

usb_flags = ('-I', str(USB_OUT), '-I', str(USB), '-I', str(KITS))
compile_cpp(USB / 'QcomDwc3.cpp', USB_OUT / 'QcomDwc3.o', usb_flags)
compile_cpp(KITS / 'UsbProbe.cpp', USB_OUT / 'UsbProbe.o', usb_flags)
usb_raw = (USB_OUT / 'QcomDwc3.o').read_bytes()
usb_found = object_symbols(usb_raw)
usb_bindings = {n: int(v, 16) + slide for n, v in usb_abi['bindings'].items()}
usb_vt = '__ZTV12QcomDwc3Xdci'
usb_entries = object_vtable(usb_raw, usb_found, usb_vt, len(usb_slots))
require(all(usb_entries), f'{usb_vt}: at least the {len(usb_slots)} AppleUSBXDCI entries')
for i, (name, word) in enumerate(usb_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == usb_slots[i][1],
            f'{usb_vt} slot {i} ({name}) signed with the original diversity {usb_slots[i][1]:#x}')
    if '12AppleUSBXDCI' in name:
        require(i not in usb_pure, f'{usb_vt} slot {i} ({name}) implements an abstract original slot')
        require(usb_bindings.setdefault(name, usb_slots[i][0] + slide) == usb_slots[i][0] + slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xdci', '__ZNK12QcomDwc3Xdci')):
        require(i < usb_abi.get('base_slots', 168), f'{usb_vt} slot {i} ({name}) is inherited from IOService')
usb_slot_by_diversity = {d: i for i, (_, d) in enumerate(usb_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXDCI' in n} - set(usb_bindings)):
    slot = usb_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None and slot not in usb_pure, f'{name}: an original concrete AppleUSBXDCI slot')
    usb_bindings[name] = usb_slots[slot][0] + slide

xhci_bindings = {n: int(v, 16) + slide for n, v in xhci_abi['bindings'].items()}
xhci_vt = '__ZTV12QcomDwc3Xhci'
xhci_entries = object_vtable(usb_raw, usb_found, xhci_vt, len(xhci_slots))
require(all(xhci_entries), f'{xhci_vt}: at least the {len(xhci_slots)} AppleUSBXHCI entries')
for i, (name, word) in enumerate(xhci_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == xhci_slots[i][1],
            f'{xhci_vt} slot {i} ({name}) signed with the original diversity {xhci_slots[i][1]:#x}')
    if '12AppleUSBXHCI' in name:
        require(xhci_bindings.setdefault(name, xhci_slots[i][0] + slide) == xhci_slots[i][0] + slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xhci', '__ZNK12QcomDwc3Xhci')):
        require(i < xhci_abi.get('base_slots', 168), f'{xhci_vt} slot {i} ({name}) is inherited from IOService')
XHCI_BASE = xhci_abi.get('base_slots', 168)
kernel_text = range(*(int(x, 16) for x in xhci_abi['kernel_text']))
xhci_io = {i for i, (t, _) in enumerate(xhci_slots[:XHCI_BASE]) if t not in kernel_text and i not in (0, 1, 7)}
for i in sorted(xhci_io):
    require('12AppleUSBXHCI' in xhci_entries[i][0] or 'QcomDwc3Xhci' in xhci_entries[i][0],
            f'{xhci_vt} slot {i} ({xhci_entries[i][0]}) reaches the original override')
xhci_slot_by_diversity = {d: i for i, (_, d) in enumerate(xhci_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXHCI' in n} - set(xhci_bindings)):
    slot = xhci_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None, f'{name}: an original concrete AppleUSBXHCI slot')
    xhci_bindings[name] = xhci_slots[slot][0] + slide
usb_bindings.update(xhci_bindings)

USB_DATA = {'__ZN12AppleUSBXDCI10gMetaClassE', '__ZTV12AppleUSBXDCI', '__ZN12AppleUSBXHCI10gMetaClassE', '__ZTV12AppleUSBXHCI'}
usb_text, usb_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(usb_bindings.items()):
    if name in USB_DATA:
        usb_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        usb_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        usb_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(USB_OUT / 'usb-bindings.S').write_text(usb_text)
(USB_OUT / 'usb-addresses.S').write_text(usb_addresses)
for stem in ('usb-bindings', 'usb-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', USB_OUT / (stem + '.S'), '-o', USB_OUT / (stem + '.o')])
usb_late = USB_OUT / 'QcomDwc3.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_QcomDwc3.cpp',
     USB_OUT / 'QcomDwc3.o', usb_late])
board_objects += [usb_late, USB_OUT / 'usb-bindings.o', USB_OUT / 'usb-addresses.o', USB_OUT / 'UsbProbe.o']
print(f'USB: {len(usb_bindings)} original bindings, {usb_vt} and {xhci_vt} match the original diversities')

# --- 5. ShengEthernet (en0 for clocksyncd / WindowServer / Wi-Fi) ---
ETH_OUT = board_dir / 'ethernet'
ETH_OUT.mkdir(parents=True, exist_ok=True)
eth_abi = json.loads(Path(__file__).resolve().with_name(f'net-ether-{BUILD}.json').read_text())
require(eth_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'Ethernet fixture of the same collection')
macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
ionet = ROOT / '.cache/IONetworkingFamily-188'
if not (ionet / 'IONetworkController.h').is_file():
    subprocess.run(['git', 'clone', '-q', '--depth', '1', '--branch', 'IONetworkingFamily-188',
                    'https://github.com/apple-oss-distributions/IONetworkingFamily.git', str(ionet)], check=True)
ionet_include = ETH_OUT / 'include/IOKit'
ionet_include.mkdir(parents=True, exist_ok=True)
if not (ionet_include / 'network').exists():
    (ionet_include / 'network').symlink_to(ionet)
compile_cpp(KITS / 'ShengEthernet.cpp', ETH_OUT / 'ShengEthernet.o',
            ('-I', str(ETH_OUT / 'include'), '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
             f'-DSHENG_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}',
             f'-DSHENG_ETHERNET_INTERFACE_SIZE={eth_abi["interface_instance_size"]}'))
eth_raw = (ETH_OUT / 'ShengEthernet.o').read_bytes()
eth_found = object_symbols(eth_raw)
eth_pure = int(eth_abi['pure_target'], 16)
eth_bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
eth_family = tuple(f'{len(c)}{c}' for c in ('IONetworkController', 'IOEthernetController', 'IONetworkMedium', 'IONetworkInterface',
                                            'IOEthernetInterface', 'IOOutputQueue'))
eth_used = {n for n, _, k in eth_found if k == 1 and any(c in n for c in eth_family)}


def family_vtable(cls, base_cls, fam_slots):
    vt = f'__ZTV{len(cls)}{cls}'
    own = (f'__ZN{len(cls)}{cls}', f'__ZNK{len(cls)}{cls}')
    fam_entries = object_vtable(eth_raw, eth_found, vt, len(fam_slots) + 1)
    require(all(fam_entries[:len(fam_slots)]) and not fam_entries[len(fam_slots)], f'{vt}: exactly the {len(fam_slots)} {base_cls} entries')
    override_slot = {}
    for i, (name, word) in enumerate(fam_entries[:len(fam_slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == fam_slots[i][1],
                f'{vt} slot {i} ({name}) signed with the original diversity {fam_slots[i][1]:#x}')
        if name.startswith(own):
            override_slot[name[len(own[0]) if name.startswith(own[0]) else len(own[1]):]] = i
        elif any(c in name for c in eth_family):
            require(fam_slots[i][0] != eth_pure, f'{vt} slot {i}: the abstract original slot is implemented')
            require(eth_bindings.setdefault(name, fam_slots[i][0] + slide) == fam_slots[i][0] + slide,
                    f'{vt} slot {i} ({name}) is the original entry')
        else:
            require(i < BASE, f'{vt} slot {i} ({name}) is a kernel method within the IOService slots')
    for name in sorted(eth_used - set(eth_bindings)):
        tail = next((name[len(q):] for q in (f'__ZN{len(base_cls)}{base_cls}', f'__ZNK{len(base_cls)}{base_cls}') if name.startswith(q)), None)
        if tail in override_slot:
            eth_bindings[name] = fam_slots[override_slot[tail]][0] + slide
    eth_used.update(e[0] for e in fam_entries[:len(fam_slots)] if not e[0].startswith(own) and any(c in e[0] for c in eth_family))
    return vt


eth_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['slots']]
interface_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['interface_slots']]
eth_vt = family_vtable('ShengEthernet', 'IOEthernetController', eth_slots)
interface_vt = family_vtable('ShengWifiInterface', 'IOEthernetInterface', interface_slots)
require(not (eth_used - set(eth_bindings)), f'Unbound Ethernet imports: {sorted(eth_used - set(eth_bindings))}')
eth_text, eth_addresses = '.text\n.p2align 2\n', ''
for name in sorted(eth_used):
    va = eth_bindings[name]
    if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
        eth_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        eth_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        eth_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(ETH_OUT / 'eth-bindings.S').write_text(eth_text)
(ETH_OUT / 'eth-addresses.S').write_text(eth_addresses)
for stem in ('eth-bindings', 'eth-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', ETH_OUT / (stem + '.S'), '-o', ETH_OUT / (stem + '.o')])
eth_late = ETH_OUT / 'ShengEthernet.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengEthernet.cpp',
     ETH_OUT / 'ShengEthernet.o', eth_late])
board_objects += [eth_late, ETH_OUT / 'eth-bindings.o', ETH_OUT / 'eth-addresses.o']
print(f'Ethernet: {len(eth_used)} original bindings, {eth_vt} matches {len(eth_slots)} diversities, {interface_vt} matches {len(interface_slots)}')

# --- 6. SoftwareAES + FairPlayIdentity ---
AES_OUT = board_dir / 'software-aes'
AES_OUT.mkdir(parents=True, exist_ok=True)
aes_abi = json.loads(Path(__file__).resolve().with_name(f'software-aes-{BUILD}.json').read_text())
require(aes_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'AES fixture of the same collection')
require(int(aes_abi['instance_size'], 16) == 0x120, 'IOAESAccelerator instance size of OriginalAESABI.h')
compile_cpp(ROOT / 'drivers/SoftwareAES/NativeAES.cpp', AES_OUT / 'NativeAES.o', ('-DNATIVE_AES_DARWIN26=1',))
aes_raw = (AES_OUT / 'NativeAES.o').read_bytes()
aes_found = object_symbols(aes_raw)
aes_slots = [(int(t, 16), int(d, 16)) for t, d in aes_abi['slots']]
aes_pure = int(aes_abi['pure_target'], 16)
aes_bindings = {n: int(v, 16) + slide for n, v in aes_abi['bindings'].items()}
aes_vt = '__ZTV9NativeAES'
aes_family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
aes_entries = object_vtable(aes_raw, aes_found, aes_vt, len(aes_slots) + 1)
require(all(aes_entries[:len(aes_slots)]) and not aes_entries[len(aes_slots)], f'{aes_vt}: exactly the {len(aes_slots)} IOAESAccelerator entries')
aes_own = ('__ZN9NativeAES', '__ZNK9NativeAES')
for i, (name, word) in enumerate(aes_entries[:len(aes_slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == aes_slots[i][1],
            f'{aes_vt} slot {i} ({name}) signed with the original diversity {aes_slots[i][1]:#x}')
    if name.startswith(aes_own):
        continue
    if any(c in name for c in aes_family):
        require(aes_slots[i][0] != aes_pure, f'{aes_vt} slot {i}: the abstract original slot is implemented')
        require(aes_bindings.setdefault(name, aes_slots[i][0] + slide) == aes_slots[i][0] + slide,
                f'{aes_vt} slot {i} ({name}) is the original entry')
    else:
        require(i < BASE, f'{aes_vt} slot {i} ({name}) is a kernel method within the IOService slots')
aes_used = {n for n, _, k in aes_found if k == 1 and any(c in n for c in aes_family)}
require(not (aes_used - set(aes_bindings)), f'AES imports bound to the collection: {sorted(aes_used - set(aes_bindings))}')
aes_used |= {e[0] for e in aes_entries[:len(aes_slots)] if not e[0].startswith(aes_own) and any(c in e[0] for c in aes_family)}
aes_text, aes_addresses = '.text\n.p2align 2\n', ''
for name in sorted(aes_used):
    va = aes_bindings[name]
    if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
        aes_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        aes_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        aes_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(AES_OUT / 'aes-bindings.S').write_text(aes_text)
(AES_OUT / 'aes-addresses.S').write_text(aes_addresses)
for stem in ('aes-bindings', 'aes-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', AES_OUT / (stem + '.S'), '-o', AES_OUT / (stem + '.o')])
aes_late = AES_OUT / 'NativeAES.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp',
     AES_OUT / 'NativeAES.o', aes_late])
compile_cpp(KITS / 'SoftwareAesProbe.cpp', AES_OUT / 'SoftwareAesProbe.o', ())
compile_cpp(KITS / 'FairPlayIdentity.cpp', AES_OUT / 'FairPlayIdentity.o', ())
board_objects += [aes_late, AES_OUT / 'aes-bindings.o', AES_OUT / 'aes-addresses.o',
                  AES_OUT / 'SoftwareAesProbe.o', AES_OUT / 'FairPlayIdentity.o']
print(f'AES: {len(aes_used)} original bindings, {aes_vt} matches the original {len(aes_slots)} diversities')

# --- 7. Archive and build-report.json ---
# Shares OriginalLegacyFramebufferABI.h and original-bindings.o with NativeLegacyDisplay; verify exact PAC vtable match.
ext_obj = OUT / 'ShengExternalDisplay.o'
compile_cpp(KITS / 'ShengExternalDisplay.cpp', ext_obj,
            ('-Oz', '-I', str(OUT), '-I', str(ROOT / 'drivers/GopFramebuffer'), '-I', str(KITS)))
ext_raw = ext_obj.read_bytes()
ext_found = object_symbols(ext_raw)
ext_vt = '__ZTV20ShengExternalDisplay'
ext_own = ('__ZN20ShengExternalDisplay', '__ZNK20ShengExternalDisplay')
ext_entries = object_vtable(ext_raw, ext_found, ext_vt, len(slots) + 1)
require(all(ext_entries[:len(slots)]) and not ext_entries[len(slots)],
        f'{ext_vt}: exact {len(slots)}-entry IOMobileFramebufferLegacy vtable')
ext_owned = []
for i, (name, word) in enumerate(ext_entries[:len(slots)]):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'{ext_vt} slot {i} ({name}) signed with IA, address diversity and original diversity {slots[i][1]:#x}')
    if name.startswith(ext_own):
        ext_owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'{ext_vt}: unresolved abstract target at slot {i}')
        require(bindings.get(name) == slots[i][0] + slide,
                f'{ext_vt} slot {i} ({name}) bound in original-bindings.S')
    else:
        require(i < BASE and slots[i][0] not in legacy_family,
                f'{ext_vt} slot {i} ({name}) inherited unchanged by original family')
require(pure <= set(ext_owned), f'{ext_vt}: every original abstract slot is implemented')
ext_undef = {n for n, _, k in ext_found if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(ext_undef <= set(bindings),
        f'{ext_vt}: every original-class import is bound: ' + ', '.join(sorted(ext_undef - set(bindings))))
ext_late = OUT / 'ShengExternalDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_ShengExternalDisplay.cpp', ext_obj, ext_late])
board_objects.append(ext_late)
print(f'ExternalDisplay: {len(ext_owned)} owned, {ext_vt} matches all {len(slots)} original diversities')
print(f'Board drivers: {len(board_objects)} objects')
archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o',
     OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
     OUT / 'KeyStoreProbe.o', keyevents_late, *board_objects])

sources = [
    ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
    ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
    ROOT / 'drivers/GopFramebuffer/NativeDpuBackend.h',
    ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h',
    ROOT / 'drivers/GopFramebuffer/NativeLatchSchedule.h',
    ROOT / 'drivers/GopFramebuffer/NativeScanReturn.h',
    ROOT / 'drivers/GopFramebuffer/NativeSnapshotPin.h',
    ROOT / 'drivers/GopFramebuffer/NativeTimedPresent.h',
    source,
    keystore_source,
    KITS / 'AksDiagExport.h',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreIdentityFile.h',
    KITS / 'ShengPowerPolicy.cpp', KITS / 'ShengPowerPolicy.h',
    KITS / 'BacklightProbe.cpp', KITS / 'OpenPanel.cpp', KITS / 'AppleARMBacklight.cpp',
    KITS / 'CpuFreqProbe.cpp', KITS / 'CpuFreqSnapshot.h', KITS / 'ThermalOpen.h',
    KITS / 'ThermalProbe.cpp', KITS / 'ThermalProbe.h', KITS / 'ThermalPolicy.h',
    KITS / 'ThermalLevel.cpp', KITS / 'ThermalLevel.h',
    KITS / 'BoardClock.cpp', KITS / 'BoardClock.h',
    KITS / 'GpuMemoryPool.cpp', KITS / 'GpuPowerProbe.cpp',
    KITS / 'GpuDcvsPolicy.h', KITS / 'GpuIfpc.h', KITS / 'GpuLlcc.h', KITS / 'GpuPowerBoard.h',
    KITS / 'WifiProbe.cpp', KITS / 'WifiNet.cpp', KITS / 'WifiAwdl.cpp',
    KITS / 'WifiAwdl.h', KITS / 'WifiAwdlCore.h', KITS / 'WifiPcieTables.h', KITS / 'WifiAwdlIoucRing.h',
    KITS / 'BluetoothProbe.cpp', KITS / 'BluetoothHciTrace.h', KITS / 'WcnPower.h',
    KITS / 'QcomRpmh.c', KITS / 'QcomRpmh.h', KITS / 'AppsSmmuLock.h',
    KITS / 'ShengScm.c', KITS / 'ShengScm.h',
    KITS / 'QcomMdt.c', KITS / 'QcomMdt.h',
    KITS / 'FatVolume.c', KITS / 'FatVolume.h',
    KITS / 'MhiBoot.c', KITS / 'MhiBoot.h',
    KITS / 'SmmuBypass.h',
    soc / 'Sm8550Gcc.c',
    KITS / 'QcomScm.h', KITS / 'Wave4Port.h',
    KITS / 'ShengDp.cpp', KITS / 'ShengDp.h', KITS / 'ShengDpCore.h',
    KITS / 'ShengQmpDpTables.h', KITS / 'ShengExternalDisplay.cpp', KITS / 'AdspProbe.cpp',
    KITS / 'AdspFirmware.c', KITS / 'ShengAdsp.h', KITS / 'GeniI2c.c',
    KITS / 'GeniI2c.h', KITS / 'QcomSmem.c', KITS / 'QcomSmem.h',
    KITS / 'QcomSmp2p.c', KITS / 'QcomSmp2p.h', KITS / 'QcomGlink.c',
    KITS / 'QcomGlink.h', KITS / 'QcomQmp.c', KITS / 'QcomQmp.h',
    KITS / 'Wave4.cpp', KITS / 'Wave4Battery.cpp', KITS / 'Wave4Policy.h',
    KITS / 'ShengGpr.c', KITS / 'ShengGpr.h',
    KITS / 'XueyingAudioReach.c', KITS / 'XueyingAudioReach.h',
    KITS / 'ShengAudioAbi.h', KITS / 'ShengAudioClient.h', KITS / 'ShengAudioStream.h',
    KITS / 'ShengAudioService.cpp', KITS / 'XueyingAudio.h',
    KITS / 'XueyingTfa9873.h', KITS / 'XueyingAudioProbe.cpp',
    KITS / 'ShengDpu9Backend.cpp', KITS / 'OpenDpuVblank.cpp',
    KITS / 'QcomQrtr.h', KITS / 'QcomQrtr.c', KITS / 'ShengQrtr.c',
    KITS / 'QcomQshPb.h', KITS / 'QcomQshAls.h', KITS / 'ShengAls.c',
    KITS / 'QcomTftpQrtr.h', KITS / 'ShengTftp.c',
    KITS / 'QcomFastrpcProto.h', KITS / 'QcomFastrpcListener.h',
    KITS / 'ShengSensorsVfs.h', KITS / 'ShengFastRpc.cpp',
    KITS / 'VideoProbe.cpp', KITS / 'VideoToolboxProbe.cpp',
    ROOT / 'scripts/build-qcom-iris.py',
    ROOT / 'kits/Sm8550Platform/Sm8550VideoCc.c',
    ROOT / 'kits/Sm8550Platform/Sm8550AppsSmmu.c',
    USB / 'QcomQmpUsb3.h', USB / 'QcomDwc3.cpp', USB / 'QcomEusb2Phy.h', USB / 'QcomUcsi.h',
    KITS / 'UsbProbe.cpp',
    KITS / 'ShengEthernet.cpp',
    ROOT / 'drivers/SoftwareAES/NativeAES.cpp', ROOT / 'drivers/SoftwareAES/OriginalAESABI.h',
    KITS / 'SoftwareAesProbe.cpp', KITS / 'FairPlayIdentity.cpp', KITS / 'FairPlayIdentity.h',
    KITS / 'HidInputProbe.cpp', KITS / 'ButtonProbe.cpp', KITS / 'ButtonChord.h', KITS / 'ShengSleep.h',
    KITS / 'TouchBoard.h', KITS / 'TouchProbe.cpp', KITS / 'GoodixGt9966.c', KITS / 'GoodixGt9966.h',
    ROOT / 'scripts/build-xueying-source-drivers.py',
    ROOT / f'scripts/hid-device-{BUILD}.json',
    ROOT / f'scripts/legacy-display-{BUILD}.json',
    ROOT / f'scripts/software-aes-{BUILD}.json',
    ROOT / f'scripts/net-ether-{BUILD}.json',
    ROOT / f'scripts/usb-xdci-{BUILD}.json',
    ROOT / f'scripts/usb-xhci-{BUILD}.json',
]
(OUT / 'build-report.json').write_text(json.dumps(dict(
    page_size=PAGE_SIZE,
    source_sha256={str(p.relative_to(ROOT)): sha(p) for p in sources if p.is_file() and p.is_relative_to(ROOT)},
    generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'],
    compiled_object_sha256=sha(obj),
    archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()},
    virtual_entries=len(slots),
    owned_entries=owned,
    inherited_native_entries=native,
    original_bindings='fixed-collection-addresses',
    original_instructions_modified=False,
), indent=2) + '\n')
print(f'Built Wave-3 display + HID/GT9966/buttons + CPUFreq + GPU + Wi-Fi + BT + AES + en0 + USB archive: {len(owned)} owned, {len(native)} native, {len(bindings)} bindings')
