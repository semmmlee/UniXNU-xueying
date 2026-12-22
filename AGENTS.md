# Agent Guide — UniXNU-xueying

This repository holds the Format 2 UniXNU device port for **OnePlus Open** (`CPH2551` / `xueying`, Qualcomm `SM8550`).

## Required Reading

- `README.md`
- `docs/HARDWARE.md`
- `porting.toml`
- `../UniXNU/docs/porting/device-repository.md`
- `../UniXNU/docs/porting/records.md`
- `../UniXNU/components.toml`

## Rules

1. Never commit OEM firmware, IPSWs, trust caches, signing keys, or captured private device logs.
2. Never claim `host-verified` or `device-verified` in `porting.toml` without a real command, 40-char commit hash, and accessible evidence log.
3. Keep initial bring-up scoped to **unfolded inner display (`2440×2268`) + `fastboot boot` + dedicated `unixnu` partition**.
4. Do not copy unlicensed original code from `oneplus-open-windows`; write clean `BSD-2-Clause-Patent` code using documented hardware specifications.
5. Re-run `UniXNU/scripts/porting-record.py check --device ../UniXNU-xueying` after every change to `board.toml`, `porting.toml`, or source paths.
