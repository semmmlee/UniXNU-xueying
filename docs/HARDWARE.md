# OnePlus Open (`xueying`) Hardware Dossier

Reference hardware facts for porting **UniXNU** to the **OnePlus Open** (model `CPH2551`, project `OP5973L1`, OEM codename `xueying`; sibling hardware `OPPO Find N3` / `PHN110`).

All entries below are factual hardware specifications compiled from public device trees (`LineageOS/android_device_oneplus_xueying`) and public SM8550 / OnePlus Open research notes (`kevinshroff/oneplus-open-windows` documentation). No proprietary binaries or unlicensed source files are copied here.

## Platform Overview

| Subsystem | OnePlus Open (`xueying`) | Notes / Comparison vs `sheng` & `aston` |
| --- | --- | --- |
| SoC | Qualcomm Snapdragon 8 Gen 2 (`SM8550-AB` / `kalama`) | Same SoC family as Xiaomi Pad 6S Pro (`sheng`) & OnePlus Ace 3 (`aston`) |
| CPU | 8 cores: 3× Cortex-A510 (E), 2× A715 + 2× A710 + 1× X3 (P) | Shared in `UniXNU-sm8550-common/dts/sm8550.dtsi` (`19.2 MHz` timer) |
| GICv3 | Distributor `0x17100000`, Redistributor `0x17180000` | Shared in `sm8550.dtsi` |
| UFS | Controller `0x01D84000`, QMP PHY `0x01D80000`, 4 KiB LBA | Shared SM8550; use dedicated `unixnu` GPT partition |
| Boot Header | Android boot image header v4 | Same as OnePlus SM8550 (`aston.toml`, `salami.toml`) |
| Inner Display | `2440×2268` @ 120 Hz, MDSS/MDP `0x0AE00000` (hw `0x90000001`) | Dual-pipe split: `VIG0` (`+0x5000`) + `VIG1` (`+0x7000`), `CTL0` (`+0x16000`) |
| Inner Framebuffer | `0xB8000000`, size `0x02B00000`, stride `9760` B, 32-bit BGRA | Same base/size as `sheng` and `aston` (`cont_splash_region`) |
| Backlight | MIPI DCS `0x51` over DSI0 | Deferred after GOP bring-up |
| Cover Display / Hinge | Secondary outer panel + hinge sensor | **Out of scope for Stages 0–3**; keep phone unfolded |
| GPU | Adreno 740 (`0x03D00000`), GMU `0x03D6A000`, SMMU `0x03DA0000` | Same silicon as `sheng`/`aston`; needs OnePlus-signed `a740_zap.mbn` |
| Inner Touch | Goodix `GT9966` over SPI (`GENI SE4`, `GPIO 44..47`) | **Different** from `sheng` (Novatek `NT36532E`) & `aston` (Synaptics `S3910`) |
| Wi-Fi / BT | Qualcomm `WCN7850` (Wi-Fi 6E PCIe0, BT 5.3 GENI UART) | Requires `PMK8550 GPIO3` `32.768 kHz` `sleep_clk` |
| Video Codec | Qualcomm Iris VPU30 (`0x0AA00000`, `CB12`, `PLL0 720 MHz`, `PAS_ID=9`) | Needs OEM `vpu30_4v.mbn`; SIDs `0x1940` / `0x1947` |
| Speakers / Audio | 3× NXP `TFA9873 B0` (I2C SE6 `0x34/0x35/0x36`, resets GPIO `50/173/56`) + `WCD9385` | Secondary TDM (`GPIO 121/123/124`, 4-slot 32-bit 48 kHz); **`0x36` is 180° phase-inverted** |
| Battery Gauges | Dual `ZY0602` fuel gauges | Different from single-gauge SM8550 devices |

## Memory Map & Reserved Carveouts

Reconciled against dumped **CPH2551_16.0.5.1301(EX01)** `uefiplat.cfg` and live Android DTB (`/memory`, `/reserved-memory`):

| Region | Base | Size | Note |
| --- | --- | --- | --- |
| `gunyah_hyp` / `cpusys_vm` / `hyp-tags` / `811D0000` | `0x80000000` | `0x01200000` | Do not touch (EL2/HYP `NOMAP`) |
| `XBL DT` | `0x81A00000` | `0x00040000` | Reserved |
| `XBL Ramdump` | `0x81A40000` | `0x001C0000` | Uncacheable reserved |
| `AOP` | `0x81C00000` | `0x000A0000` | Uncacheable reserved |
| `UEFI Log` | `0x81CE4000` | `0x00010000` | Uncacheable reserved |
| `SMEM` | `0x81D00000` | `0x00200000` | Uncacheable reserved |
| `PIL Reserved` | `0x8A800000` | `0x18280000` | **Silicon-verified** (was `0x18A80000` in early draft) |
| `ADSP SLPI tail` | `0xA2A80000` | `0x00800000` | Tail of `adspslpi_region@9ea00000+0x4880000` |
| `Display Demura` | `0xA3280000` | `0x02300000` | OEM `uefiplat.cfg` spans `0xA2A80000+0x02B00000` |
| `DBI Dump` | `0xA6100000` | `0x00F00000` | NoHob MMIO dump |
| `FD Reserved` | `0xA7000000` | `0x00100000` | Guard inside stock `0xA7000000+0x00400000` window |
| `UEFI FD` | `0xA7100000` | `0x00300000` | **Silicon-verified window**; matches `aston.toml` & `SHENG_RD_MAILBOX_ADDR 0xA70FF000` |
| `UEFI FD Reserved` | `0xA7400000` | `0x00200000` | Reserved |
| `UEFI Stack` | `0xA760D000` | `0x00040000` | Matches `uefiplat.cfg` |
| `Kernel` | `0xA8000000` | `0x10000000` | Reserved |
| `Display Reserved` | `0xB8000000` | `0x02B00000` | `cont_splash_region` (`2440×2268` inner framebuffer) |
| `DXE Heap` | `0xBAB00000` | `0x0D1C0000` | Conventional RAM for DXE |
| `mpss_dsm_region` | `0xD4D00000` | `0x03300000` | `no-map` modem DSM carveout |
| `TZ / XBL_SC / CPUCP / QTEE` | `0xD8000000` | `0x00800000` | `no-map` security carveouts |
| `TZApps Reserved` | `0xD8800000` | `0x07400000` | TrustZone apps |
| `hwfence-shmem` | `0xE6440000` | `0x002DD000` | `no-map` hardware fence shared memory |
| `Oplus VM Reserved` | `0xF3800000` | `0x0C000000` | `trust_ui_vm` + `oem_vm` rings/swiotlb/pool |
| `NOMAP` (upper) | `0xFF800000` | `0x00800000` | Includes `llcc_lpi_region@ff800000+0x600000` |
| `DRAM bank 1 low` | `0x880000000` | `0x35700000` | 855 MiB (live 16 GiB `/memory`) |
| `DRAM bank 1 high` | `0x8C0000000` | `0x340000000` | 13 GiB (`0x8C0000000..0xC00000000`) |

## Silicon-Verified Unit Data (`CPH2551_16.0.5.1301(EX01)`)

Verified directly from an unlocked International OnePlus Open (`OP5973L1`, `16 GiB RAM / 512 GB UFS`, active slot `_a`):

- **DTB Identifiers**: `qcom,msm-id = <0x207 0x20000 0x207 0x10000 0x218 0x20000 0x218 0x10000>`, `qcom,board-id = <0x10008 0x0>`.
- **OEM `uefiplat.cfg`**: `SecPagePoolCount = 0x1800`, `UEFI FD = 0xA7000000 + 0x00400000`, `PIL Reserved = 0x8A800000 + 0x18280000`.
- **Verified Device Tree Nodes**:
  - Inner touch: `/soc/qcom,qupv3_1_geni_se@ac0000/spi@a90000/goodix_gt9966@0` (`goodix-gt9966`, `status = "ok"`).
  - Cover touch: `/soc/qcom,qupv3_2_geni_se@8c0000/spi@888000/goodix_gt9916@0` (`goodix-gt9916`, `status = "ok"`).
  - Speakers: `i2c@a98000/tfa98xx@{34,35,36}` (`nxp,tfa98xx`, `status = "ok"`; `0x36` is 180° phase-inverted).
- **Dual-System UFS `/dev/block/sda` Layout** (`4096`-byte logical sectors, total `123,812,864` sectors / `472.31 GiB`):
  - `sda14` (`userdata`): `LBA 4,555,500 .. 84,491,007` (`304.93 GiB`, shrunk losslessly online via `F2FS_IOC_RESIZE_FS`).
  - `sda15` (`unixnu`): `LBA 84,491,008 .. 123,812,607` (exact **`150.00 GiB`**, `161,061,273,600` bytes, `1 MiB` aligned).

## Key Safety Notes

1. **EDL / 9008 risk**: OnePlus / Oplus SM8550 devices require authorization for EDL flashing. Always test with `fastboot boot <image>` and back up `boot`, `init_boot`, `vendor_boot`, `persist`, `modemst1`, `modemst2`, `fsg`, and `cdt` first.
2. **MDP register probing**: Do not read guessed MDP offsets not listed in the stock DT; doing so can hard-hang the SoC.
3. **Android userdata safety**: Always target a dedicated GPT partition named `unixnu` rather than flashing over Android `userdata`.
