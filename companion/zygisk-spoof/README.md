# Zygisk Stock-Identity Shield & Game Hardware Spoof (`KGX_PIShield`)

This directory contains the C++17 source for the **Zygisk API v4** companion library ([src/main.cpp](src/main.cpp)), compiled to `module/zygisk/arm64-v8a.so`.

## Purpose & Dual-Mode Behaviour
Reads `/data/adb/ksu_gaming_x/config/global.conf`, `/data/adb/ksu_gaming_x/state/orig_props.tsv`, `/data/adb/ksu_gaming_x/state/active_spoof.env`, `/data/adb/ksu_gaming_x/state/game_hw_spoof.env`, `/data/adb/ksu_gaming_x/config/spoof_denylist.list`, and `games.tsv`/`custom_games.tsv`:

1. **Stock-Identity Shield (`MODE_SHIELD_STOCK`)**:
   - Isolates Google Play Services / Play Store / GSF / Wallet (`PLAY_INTEGRITY_SHIELD=1`), Android/OEM Settings (`SPOOF_EXCLUDE_SETTINGS=1`), and user-selected packages in `spoof_denylist.list` back to the genuine stock values from `orig_props.tsv` using `__system_property_*` PLT hooks, `android.os.SystemProperties` JNI hooks, and `android.os.Build` field restoration.
2. **In-Process Game Hardware Spoof (`MODE_GAME_HW`)**:
   - Activates **only** inside enabled game packages (`games.tsv` / `custom_games.tsv`, strictly skipping system/Google/OEM/Settings/denylisted apps and `system_server`).
   - **Chipset (SoC)**: Overrides `Build.SOC_MODEL`, `Build.SOC_MANUFACTURER`, `Build.BOARD`, `Build.HARDWARE`, game/JNI queries for `ro.soc.*`, `ro.board.platform`, `ro.product.board`, `ro.hardware*`, `ro.chipname`, `ro.mediatek.platform`, and `Hardware :` in `/proc/cpuinfo` via `memfd_create`, without touching HAL/driver libraries (`libcutils`, `libbase`, `libhardware`, `libEGL`, `libvulkan`) or global `system.prop`.
   - **RAM**: Overrides `android.os.Process.getTotalMemory`/`getFreeMemory`, `sysconf(_SC_PHYS_PAGES/_SC_AVPHYS_PAGES)`, `sysinfo()`, and `/proc/meminfo` (never downgrading below physical RAM).
   - **Late-Loaded `.so` Patching**: Hooks `dlopen` / `android_dlopen_ext` in ART/nativeloader to patch GOT/PLT entries (`R_AARCH64_JUMP_SLOT` / `R_AARCH64_GLOB_DAT`) on `/data/app/*.so` engine libraries loaded after `postAppSpecialize()` (skipping common anti-cheat modules and never calling Zygisk `Api*` after `postAppSpecialize`).
3. **All other processes & `system_server`** unload immediately via `DLCLOSE_MODULE_LIBRARY`. Never modifies verified boot, `ro.serialno`, IMEI, `GL_RENDERER`, or attestation keys.

> **Verification note**: Compiles cleanly on NDK API 29 (`-static-libstdc++`, zero `libc++_shared.so`); Stage 6 ELF checks pass in CI. Physical device game verification is currently limited to `MODE_SHIELD_STOCK` on Samsung Galaxy S22 (Exynos); `MODE_GAME_HW` is mock-verified and ELF-audited.

## Building with Android NDK (ARM64)
Built directly via `scripts/build_rust.py` (`aarch64-linux-android29-clang++ -std=c++17 -shared -fPIC -fno-exceptions -fno-rtti -static-libstdc++ -llog -ldl`), referencing the unmodified Zygisk API v4 header in [include/zygisk.hpp](include/zygisk.hpp) (Copyright 2022–2023 John "topjohnwu" Wu). Requires ReZygisk or Zygisk Next on the target device.
