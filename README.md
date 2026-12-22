# UniXNU-xueying

Format 2 [UniXNU](https://github.com/UniXNU/UniXNU) device repository scaffold for the **OnePlus Open** (model `CPH2551`, project `OP5973L1`, codename `xueying`; Qualcomm Snapdragon 8 Gen 2 / `SM8550`).

> **Status:** Initial Format 2 scaffold (`configuration`, `packaging`, and `diagnostics` files created). Not yet built on Linux/macOS or tested on hardware. No proprietary OEM firmware or Apple binaries are included.

## Scope

- **Target OS profile:** `ipados-27.0.1-24A446` (16 KiB CPU + 4 KiB GPU SMMU hybrid default; optional 4 KiB CPU config in `configs/xueying_ipados27_4k_defconfig`).
- **Display target:** Unfolded inner display only (`2440×2268` @ 120 Hz, `0xB8000000`). Cover screen & hinge are deferred.
- **Storage strategy:** Dedicated GPT partition named `unixnu` (leaves Android `userdata` untouched).
- **Sibling repositories:**
  - `../UniXNU` — core framework & build driver
  - `../UniXNU-sm8550-common` — shared SM8550 platform support
  - `../uefi-xueying` — Mu-Silicium / `uefi-sheng` UEFI platform overlay for `xueying`

## Prerequisites (Linux / WSL2 or macOS)

Windows PowerShell is not supported for building XNU or EDK2 firmware. On Linux (WSL2 Ubuntu) or macOS with Python 3.11+, LLVM, `dtc`, `mtools`, and `fastboot`:

```sh
cd ../UniXNU
./unixnu defconfig xueying_ipados27_defconfig -D ../UniXNU-xueying
./unixnu fetch
./unixnu status --json
python3 scripts/porting-record.py check --device ../UniXNU-xueying
```

For packaging dry-run from this repository:

```sh
scripts/package.sh --dry-run --os 27 --page-size 16k --gpu-backend native
```

## Required Device Inputs Before First Boot

1. Full backup of critical partitions (`boot`, `init_boot`, `vendor_boot`, `persist`, `modemst1/2`, `fsg`).
2. Dumped Android FDT (`/sys/firmware/fdt` or extracted from `vendor_boot`) to reconcile `/reserved-memory` against [docs/HARDWARE.md](docs/HARDWARE.md) and `uefi-xueying`.
3. `uefiplat.cfg` extracted from `uefi.img` / `xbl.img` to confirm `FD_BASE` / `FD_SIZE` (`0xC7CC0000+0x400000` vs `0xA7100000+0x300000`).
4. 4 KiB-sector GPT layout (`sgdisk -p /dev/block/sda`) before populating `[userdata]` `first_lba`/`last_lba`.

## References

- [docs/HARDWARE.md](docs/HARDWARE.md) — Verified hardware dossier and `sheng`/`aston` diff table.
- [porting.toml](porting.toml) — Structured UniXNU porting record.
- [UniXNU Porting Guide](https://unixnu.com/porting/)
