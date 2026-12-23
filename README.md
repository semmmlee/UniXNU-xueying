# UniXNU-xueying

Format 2 [UniXNU](https://github.com/UniXNU/UniXNU) device repository scaffold for the **OnePlus Open** (model `CPH2551`, project `OP5973L1`, codename `xueying`; Qualcomm Snapdragon 8 Gen 2 / `SM8550`).

> **Status** The macOS port is in bring-up. A successful package build does not demonstrate a hardware boot. OEM GPU firmware and board-specific power tables are excluded from public builds.

## Scope

- **Target OS profile:** `macos-27.3-26C5035r` (16 KiB CPU + 4 KiB GPU SMMU hybrid default; optional 4 KiB CPU config in `configs/xueying_macos_4k_defconfig`).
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
./unixnu defconfig xueying_macos_defconfig -D ../UniXNU-xueying
./unixnu fetch
./unixnu status --json
python3 scripts/porting-record.py check --device ../UniXNU-xueying
```

For packaging dry-run from this repository:

```sh
scripts/package.sh --dry-run --os macos --page-size 16k --gpu-backend native
```

## First installation

Run `python3 scripts/check-package.py` from this checkout with a sibling UniXNU checkout. The upstream arm64e adapter expects the Open package at `kits/sheng`. The board identity and output directory remain `xueying`.

The workflow builds boot and payload artifacts. Build the separate system disk locally on a configured macOS or Linux host, using the same 26C5035r inputs and the shipped policy headers. Run from this device repository after the fetch step.

```sh
python3 scripts/build-root-storage.py --ipsw /path/to/26C5035r.ipsw
```

If the boot workflow overrides the default Data size, pass the same value via `--data-gib`. The helper creates `unixnu/unixnu-root.img` and its JSON report under the UniXNU build directory. It checks the three images and block tables, reserves Data and log space, and never invokes a flashing utility. Use only the dedicated `unixnu` partition. Never use Android `userdata`. Review the actual GPT layout and preserve the original backups before any device test. Initial boot testing is limited to the unfolded inner panel and temporary boot.

## References

- [docs/HARDWARE.md](docs/HARDWARE.md) — Verified hardware dossier and `sheng`/`aston` diff table.
- [porting.toml](porting.toml) — Structured UniXNU porting record.
- [UniXNU Porting Guide](https://unixnu.com/porting/)


See [Wave 4 bring-up](docs/WAVE4.md) for the experimental DP, USB-C, battery and amplifier paths, tests and hardware gaps.
