# Device Profile Database, Whole-System Spoof & Zygisk Stock-Identity Shield

> **Language**: **English** | [Tiếng Việt](vi/device-database.md)

## 1. Purpose
Explains how the 34-device profile database (`devices.tsv`/`devices.json`), GPU scoring engine (`matcher.sh`), safe system-wide spoofing (`spoof.sh`), and Zygisk Shield (`companion/zygisk-spoof/`) work together without breaking Settings, Google Play, or user-excluded apps.

---

## 2. Device Database & Compatibility Scoring
Bundled in Git with **34 curated device profiles** in [module/data/devices.tsv](../module/data/devices.tsv) and **31 games** in [module/data/games.tsv](../module/data/games.tsv).

Additionally, the engine supports **External File-List Catalogs** (kept **strictly internal/out of Git & GitHub Releases** via `.gitignore` and `build_zip.py` release guards):
- **Priority resolution order** (`matcher.sh`, `kgxctl`, and Rust `kgx-core`): `custom_profiles.tsv` (manual user entries) -> `device_catalog.tsv` (persistent user-imported file list under `/data/adb/ksu_gaming_x/profiles/`, preserved across module upgrades) -> `devices.tsv` (34 curated built-in profiles) -> `devices_extended.tsv` (optional local **2015–2026** extended catalog, gitignored; public/release builds in `dist/` **never** bundle `devices_extended.*`, while internal builds require `build_zip.py --internal-extended` under `local/`).
- **2015–2026 Android & Apple iPhone/iPad support**: Includes 18 chipset presets in [module/data/chipsets.tsv](../module/data/chipsets.tsv) (including `apple_a15`, `apple_a16`, `apple_a17_pro`, `apple_a18_pro`, and `apple_a19_pro`).
  > **Apple/iPhone Honest Limitation**: iPhone and iPad Pro profiles change Android identity properties and GameHW SoC/RAM strings to Apple identifiers (and are always scored `GPU_MISMATCH` for Android Adreno/Mali auto-matching so Android game presets are never hijacked). They **cannot** execute iOS binaries or unlock server/client features compiled exclusively for iOS builds.
In `auto` mode, `matcher_select_auto_profile()` scores profiles using:
- Real device GPU family (`adreno`, `mali`, `xclipse`, or neutral if `unknown`) vs profile GPU.
- Game whitelist preference (`preferred_adreno` / `preferred_mali`).
- Hardware tier distance (`HW_TIER`).
- Supported refresh rate compatibility (`DISPLAY_MAX_HZ`).

> [!IMPORTANT]
> **Manage Expectations**: Database matching (*OPTIMAL / COMPATIBLE*) is a GPU/tier scoring heuristic — **it does NOT guarantee smooth performance or that a game publisher will unlock 120 FPS**. Some games also inspect hardware attestation, `GL_RENDERER` strings, or active display Hz.

---

## 3. Safe Whole-System Spoof (`spoof.sh`)
- Before applying any profile, `spoof_capture_original()` records all stock properties into `/data/adb/ksu_gaming_x/state/orig_props.tsv`.
- Applies properties via `resetprop` and `system.prop` covering **only** model/brand/manufacturer/device/product/marketname (`GLOBAL_SPOOF_PROFILE`).
- **Strictly protected**: never touches `ro.serialno`, `ro.boot.*`, `ro.crypto.*`, `ro.debuggable`, `ro.secure`, `ro.adb.secure`, IMEI, or forces `ro.build.fingerprint` into `system.prop`.

---

## 4. Zygisk Stock-Identity Shield & Spoof Denylist (`arm64-v8a.so`)
Because global spoofing lets games inspect both Java `android.os.Build` and native `SystemProperties` at startup, excluded processes use our Zygisk API v4 library (`companion/zygisk-spoof/src/main.cpp`):
1. **Google Play Services / Store / GSF / Wallet** (`PLAY_INTEGRITY_SHIELD=1`): Restores genuine stock properties inside GMS/DroidGuard, Play Store, GSF, and Google Wallet.
   - *Transparency note*: This prevents module spoofing from corrupting stock device identity during Play Integrity checks. It does **not** guarantee passing Play Integrity (`BASIC`/`DEVICE`/`STRONG`), which depends on bootloader status, root hiding, and separate modules like PIF/TrickyStore.
2. **Android / Samsung / OEM Settings** (`SPOOF_EXCLUDE_SETTINGS=1`): Keeps genuine device info inside `com.android.settings*`, `com.samsung.android.app.settings*`, `com.samsung.android.settings*`, `com.miui.settings`, `com.oplus.settings`, and `com.coloros.settings`.
3. **User Spoof Denylist (`config/spoof_denylist.list`)**: Any app checked under **Spoof Denylist** in the Companion APK (or added via `kgxctl spoof denylist-add <pkg>`) sees genuine stock hardware properties.

---

## 5. In-Process Game Hardware Spoof — Chipset (SoC) & RAM (`MODE_GAME_HW`)
Many strict games check not only `Build.MODEL` / `Build.BRAND`, but also the **Chipset (SoC)** and **RAM capacity** before exposing Ultra HD graphics or high-FPS toggles.

Because changing `ro.hardware`, `ro.board.platform`, or `ro.product.board` globally in `system.prop` or via `resetprop` breaks Android HAL loading (`gralloc`, `vulkan`, `audio`, `camera`) and causes bootloops, KSU Ultimate Gaming X applies Chipset and RAM spoofing **strictly in-process inside enabled game processes** via Zygisk:
1. **13 Chipset Presets ([chipsets.tsv](../module/data/chipsets.tsv) / [chipsets.json](../module/data/chipsets.json))**: Covers Qualcomm Snapdragon (`sm8850`, `sm8750`, `sm8650`, `sm8550`, `sm8475`, `sm8450`, `sm6650`), MediaTek Dimensity (`mt6991`, `mt6989`, `mt6985`, `mt6897`), Samsung Exynos (`s5e9945`), and Google Tensor (`tensor_g3`).
   - In `auto` mode (`SPOOF_CHIPSET_PRESET=auto` / `SPOOF_RAM_GB=auto`), the target SoC and RAM follow the active `GLOBAL_SPOOF_PROFILE` (e.g. `galaxy_s26_ultra` → `SM8850` + `16 GB`; `redmagic_11_pro` → `SM8850` + `24 GB`).
2. **Chipset Spoof Scope**: Inside enabled games (`games.tsv` + enabled rows in `custom_games.tsv`, excluding denylist & system packages), overrides `android.os.Build.SOC_MODEL` / `SOC_MANUFACTURER` / `BOARD` / `HARDWARE`, native/JNI `ro.soc.*` / `ro.board.platform` / `ro.product.board` / `ro.hardware*` / `ro.chipname` / `ro.mediatek.platform` queries (plus `/proc/cpuinfo` `Hardware :` via `memfd_create` while keeping CPU ISA `Features` intact). HAL/driver system libs (`libcutils`, `libbase`, `libEGL`, `libvulkan`) are never hooked.
3. **RAM Spoof Scope**: Inside enabled games, reports elevated RAM (`8` / `12` / `16` / `24 GB`) across `android.os.Process.getTotalMemory()` / `getFreeMemory()`, `sysconf(_SC_PHYS_PAGES / _SC_AVPHYS_PAGES)`, `sysinfo()`, and virtual `/proc/meminfo` (never downgrading below physical hardware RAM).
4. **Honest Technical Limits**:
   - **Does NOT fake cross-vendor `GL_RENDERER` / `GL_VENDOR`** (spoofing Adreno renderer strings on Mali/Xclipse GPUs triggers broken shader paths and crashes).
   - **Does NOT spoof `system_server`**: Android's `ActivityManager.getMemoryInfo()` fetches totals over Binder from `system_server` (which also governs LMK/OOM), so Java callers using `ActivityManager.MemoryInfo` directly rather than `Process.getTotalMemory()`, `sysconf`, `sysinfo`, or `/proc/meminfo` still read system RAM.
   - Force-close/restart a game after changing Chipset or RAM settings; if the game is not in the built-in 31-game list, add it via Tab 1 (**+ Add App**).
   - Currently compiled & Stage 3–6 mock/ELF-verified; physical-device testing across strict games is still pending.

---

## 6. CLI Verification & Control
```sh
# Check Zygisk Shield & GameHW diagnostic status
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof diag"

# List bundled chipset presets (18 SoCs, incl. Apple A15–A19 Pro)
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof chipsets"

# Customize Game-Only Chipset & RAM Spoof
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_CHIPSET_ENABLED 1"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_CHIPSET_PRESET sm8850"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_RAM_ENABLED 1"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_RAM_GB 24"

# External File-List Device Catalog Updater (.tsv 15-col or compact |-delimited .list)
# Allowed roots: /sdcard/, /storage/emulated/0/, /data/local/tmp/, /data/adb/ksu_gaming_x/
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl profiles import /sdcard/Download/kgx_devices_2015_2026.tsv replace"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl profiles import /sdcard/Download/extra_phones.list merge"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl profiles catalog-status"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl profiles clear-catalog"

# List apps currently excluded from spoofing
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof denylist"

# Add or remove a package from Spoof Denylist
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof denylist-add ru.andr7e.deviceinfohw"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof denylist-remove ru.andr7e.deviceinfohw"

# Disable spoofing completely (restore stock properties & clear GameHW state)
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof restore"
```
Sample log output when active (`logcat -d -s KGX_PIShield`):
`I KGX_PIShield: Shield active in com.google.android.gms.unstable (20 props, jni=1, scope=pi): V2425A -> stock SM-S901B (r0s)`
`I KGX_PIShield: GameHW active in com.tencent.ig (chipset=SM8850[canoe/qcom], ram=16GB, jni=2, proc_jni=2)`

---

## 7. Important Notes When Updating Denylist or Presets
- Updates to `spoof_denylist.list` and `SPOOF_EXCLUDE_SETTINGS` are detected dynamically via `mtime`/`size`, taking effect on the **next cold launch** of each target app (Force Stop running apps first).
- After upgrading `zygisk/arm64-v8a.so` itself, perform a clean reboot / Soft-Reboot so `zygote64` loads the new `.so`. **Never** overwrite a live `.so` mapped in `zygote64` RAM using `unzip -o`.
