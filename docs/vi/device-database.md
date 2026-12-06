# Device Profile Database, Whole-System Spoof & Zygisk Stock-Identity Shield

> **Ngôn ngữ**: [English](../device-database.md) | **Tiếng Việt**

## 1. Mục đích
Giải thích cách cơ sở dữ liệu 34 thiết bị (`devices.tsv`/`devices.json`), hệ thống chấm điểm khớp GPU (`matcher.sh`), spoof toàn hệ thống an toàn (`spoof.sh`) và lá chắn Zygisk (`companion/zygisk-spoof/`) hoạt động cùng nhau mà không làm hỏng thông tin nhận diện cho Cài đặt, Google Play hay các app bạn muốn loại trừ.

---

## 2. Cơ sở dữ liệu thiết bị & chấm điểm tương thích
Module đi kèm **34 hồ sơ thiết bị chuẩn** trong [module/data/devices.tsv](../../module/data/devices.tsv) và **31 tựa game** trong [module/data/games.tsv](../../module/data/games.tsv) trên Git.

Ngoài ra, engine còn hỗ trợ **Trình cập nhật File List dòng máy rời** (giữ **tuyệt đối nội bộ / gitignored**, không đẩy file list lớn lên Git hay GitHub Releases):
- **Thứ tự ưu tiên tra cứu** (`matcher.sh`, `kgxctl` và Rust `kgx-core`): `custom_profiles.tsv` (máy tự tạo) -> `device_catalog.tsv` (danh sách người dùng import tại `/data/adb/ksu_gaming_x/profiles/`, được bảo toàn khi nâng cấp module) -> `devices.tsv` (34 máy gốc) -> `devices_extended.tsv` (file danh sách **2015–2026** cục bộ tùy chọn, được `.gitignore`; bản ZIP công khai trong `dist/` **không bao giờ** kèm file này, bản nội bộ đóng gói riêng vào `local/*-INTERNAL-EXTENDED.zip` qua `--internal-extended`).
- **Hỗ trợ máy Android & Apple iPhone/iPad (2015–2026)**: Đã bổ sung 18 preset SoC trong [module/data/chipsets.tsv](../../module/data/chipsets.tsv) (gồm cả `apple_a15`, `apple_a16`, `apple_a17_pro`, `apple_a18_pro`, `apple_a19_pro`).
  > **Giới hạn thực tế của profile Apple/iPhone**: Profile iPhone/iPad Pro chỉ thay đổi chuỗi nhận diện Apple (`iPhone17,2`, SoC/RAM) trong Android; thuật toán chấm điểm luôn gắn `GPU_MISMATCH` để không làm sai lệch auto-match của game Android. Profile này **không thể** chạy file thực thi iOS hay mở khóa tính năng chỉ biên dịch riêng cho bản client iOS.
Khi ở chế độ `auto`, `matcher_select_auto_profile()` tính điểm dựa trên:
- Họ GPU thật của máy (`adreno`, `mali`, `xclipse`, hoặc neutral khi `unknown`) vs GPU của profile.
- Ưu tiên whitelist của game (`preferred_adreno` / `preferred_mali`).
- Khoảng cách phân khúc phần cứng (`HW_TIER`).
- Khả năng hỗ trợ tần số quét của màn hình (`DISPLAY_MAX_HZ`).

> [!IMPORTANT]
> **Cảnh báo hiểu đúng**: Khớp điểm trong cơ sở dữ liệu (*OPTIMAL / COMPATIBLE*) là phép so logic theo GPU/tier, **không đồng nghĩa thiết bị của bạn chắc chắn chạy mượt hoặc được nhà phát hành game mở khóa 120 FPS**. Một số game kiểm tra thêm chứng thực phần cứng, GPU renderer string (`GL_RENDERER`) hoặc tần số màn hình thực tế.

---

## 3. Spoof toàn hệ thống an toàn (`spoof.sh`)
- Trước khi áp bất kỳ profile nào, `spoof_capture_original()` lưu nguyên trạng các thuộc tính gốc vào `/data/adb/ksu_gaming_x/state/orig_props.tsv`.
- Áp thuộc tính qua `resetprop` và ghi `system.prop` **chỉ gồm** thông tin model/brand/manufacturer/device/product/marketname (`GLOBAL_SPOOF_PROFILE`).
- **Tuyệt đối không** sửa: `ro.serialno`, `ro.boot.*`, `ro.crypto.*`, `ro.debuggable`, `ro.secure`, `ro.adb.secure`, IMEI, và không ép `ro.build.fingerprint` vào `system.prop`.

---

## 4. Zygisk Stock-Identity Shield & Spoof Denylist (`arm64-v8a.so`)
Vì Spoof áp toàn hệ thống để game đọc đúng `android.os.Build` + `SystemProperties` ngay từ khi khởi động, những ứng dụng cần thấy máy thật sẽ dùng thư viện Zygisk API v4 tại `companion/zygisk-spoof/src/main.cpp`:
1. **Google Play Services / Store / GSF / Wallet** (khi `PLAY_INTEGRITY_SHIELD=1`): Tự động trả về thông số máy gốc cho GMS/DroidGuard, Play Store, GSF, Google Wallet.
   - *Lưu ý minh bạch*: Tính năng này chỉ giúp tránh việc spoof tên máy của module làm sai lệch danh tính máy khi kiểm tra Play Integrity. Module **không** cam kết vượt qua Play Integrity (`BASIC`/`DEVICE`/`STRONG`) — kết quả Play Integrity phụ thuộc trạng thái bootloader, KernelSU, TrickyStore/PIF và môi trường riêng của từng máy.
2. **Ứng dụng Cài đặt Android / Samsung / OEM** (khi `SPOOF_EXCLUDE_SETTINGS=1`): Tự khôi phục tên máy gốc cho `com.android.settings*`, `com.samsung.android.app.settings*`, `com.samsung.android.settings*`, `com.miui.settings`, `com.oplus.settings`, `com.coloros.settings`.
3. **Spoof Denylist do người dùng chọn (`config/spoof_denylist.list`)**: Mọi app bạn tick trong thẻ **Spoof Denylist** trên Companion APK (hoặc thêm qua `kgxctl spoof denylist-add <pkg>`) đều nhận thông tin máy gốc thay vì máy spoof.

---

## 5. Spoof Phần Cứng Trong Game — Chipset (SoC) & RAM (`MODE_GAME_HW`)
Nhiều tựa game khó tính không chỉ kiểm tra `Build.MODEL` / `Build.BRAND` mà còn đọc **Chipset (SoC)** và **dung lượng RAM** để mở đồ họa Ultra / mức FPS tối đa.

Vì việc sửa toàn hệ thống (`system.prop` / `resetprop`) các thuộc tính như `ro.hardware`, `ro.board.platform`, hay `ro.product.board` sẽ làm gãy quá trình nạp HAL (`gralloc`, `vulkan`, `audio`, `camera`) và gây **bootloop**, KSU Ultimate Gaming X thực hiện spoof Chipset và RAM **chỉ bên trong tiến trình game** qua Zygisk:
1. **13 cấu hình Chipset mẫu ([chipsets.tsv](../../module/data/chipsets.tsv) / [chipsets.json](../../module/data/chipsets.json))**: Hỗ trợ Qualcomm Snapdragon (`sm8850`, `sm8750`, `sm8650`, `sm8550`, `sm8475`, `sm8450`, `sm6650`), MediaTek Dimensity (`mt6991`, `mt6989`, `mt6985`, `mt6897`), Samsung Exynos (`s5e9945`) và Google Tensor (`tensor_g3`).
   - Ở chế độ `auto` (`SPOOF_CHIPSET_PRESET=auto` / `SPOOF_RAM_GB=auto`), SoC và RAM mục tiêu tự đồng bộ theo `GLOBAL_SPOOF_PROFILE` (VD `galaxy_s26_ultra` → `SM8850` + `16 GB`; `redmagic_11_pro` → `SM8850` + `24 GB`).
2. **Phạm vi Spoof Chipset**: Chỉ kích hoạt trong các game đang bật tối ưu (`games.tsv` + `custom_games.tsv`, loại trừ hoàn toàn app hệ thống, Google, Cài đặt và `spoof_denylist.list`). Ghi đè `Build.SOC_MODEL`, `Build.SOC_MANUFACTURER`, `Build.BOARD`, `Build.HARDWARE`, các truy vấn `ro.soc.*`, `ro.board.platform`, `ro.product.board`, `ro.hardware*`, `ro.chipname`, `ro.mediatek.platform` trong tiến trình game và dòng `Hardware :` của `/proc/cpuinfo` qua `memfd_create` (giữ nguyên toàn bộ CPU ISA `Features`). Tuyệt đối không hook thư viện HAL/driver (`libcutils`, `libbase`, `libEGL`, `libvulkan`).
3. **Phạm vi Spoof RAM**: Chỉ kích hoạt trong game, nâng mức RAM báo cáo (`8` / `12` / `16` / `24 GB`) qua `android.os.Process.getTotalMemory()` / `getFreeMemory()`, `sysconf(_SC_PHYS_PAGES / _SC_AVPHYS_PAGES)`, `sysinfo()` và `/proc/meminfo` ảo hóa (không bao giờ hạ thấp dưới RAM thật của máy).
4. **Giới hạn kỹ thuật minh bạch**:
   - **Không giả mạo `GL_RENDERER` / `GL_VENDOR` khác hãng GPU** (ép chuỗi Adreno lên GPU Mali/Xclipse dễ gây sai đường dẫn shader và văng/đen màn hình).
   - **Không spoof `system_server`**: Hàm Java `ActivityManager.getMemoryInfo()` gọi qua Binder từ `system_server` (nơi quản lý LMK/OOM), nên app Java chỉ dùng `ActivityManager.MemoryInfo` thay vì `Process.getTotalMemory`, `sysconf`, `sysinfo` hoặc `/proc/meminfo` vẫn đọc RAM thật.
   - Đóng hẳn game và mở lại sau khi đổi Chipset/RAM; nếu game nằm ngoài DB 31 game mặc định, hãy thêm ở tab Game (**+ Thêm App**).
   - Hiện đã biên dịch ELF ARM64 sạch và xác minh qua bộ mock/ELF Stage 3–6; chưa có dữ liệu đo trực tiếp trên game thật.

---

## 6. Cách kiểm tra & điều khiển
```sh
# Kiểm tra trạng thái Zygisk Shield & GameHW diag
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof diag"

# Xem danh sách 18 preset Chipset tích hợp (gồm cả Apple A15–A19 Pro)
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof chipsets"

# Tùy biến Spoof Chipset & RAM riêng cho game
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_CHIPSET_ENABLED 1"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_CHIPSET_PRESET sm8850"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_RAM_ENABLED 1"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl engine set SPOOF_RAM_GB 24"

# Trình cập nhật File List dòng máy rời (.tsv 15 cột hoặc .list phân tách dấu |)
# Thư mục cho phép: /sdcard/, /storage/emulated/0/, /data/local/tmp/, /data/adb/ksu_gaming_x/
su -c "/data/adb/modules/ksu_ultimate-gaming-x/bin/kgxctl profiles import /sdcard/Download/kgx_devices_2015_2026.tsv replace"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl profiles import /sdcard/Download/extra_phones.list merge"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl profiles catalog-status"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl profiles clear-catalog"

# Xem danh sách app đang loại trừ spoof
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof denylist"

# Thêm hoặc xóa 1 package khỏi denylist
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof denylist-add ru.andr7e.deviceinfohw"
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof denylist-remove ru.andr7e.deviceinfohw"

# Tắt hoàn toàn spoof (về thông số gốc & xóa trạng thái GameHW)
su -c "/data/adb/modules/ksu_ultimate_gaming_x/bin/kgxctl spoof restore"
```
Log trên máy khi Zygisk hoạt động (`logcat -d -s KGX_PIShield`):
`I KGX_PIShield: Shield active in com.google.android.gms.unstable (20 props, jni=1, scope=pi): V2425A -> stock SM-S901B (r0s)`
`I KGX_PIShield: GameHW active in com.tencent.ig (chipset=SM8850[canoe/qcom], ram=16GB, jni=2, proc_jni=2)`

---

## 7. Lưu ý quan trọng khi cập nhật Denylist hoặc cấu hình game
- Danh sách `spoof_denylist.list` và `SPOOF_EXCLUDE_SETTINGS` được companion của Zygisk kiểm tra theo `mtime`/`size`, nên có hiệu lực cho **lần khởi chạy tiến trình mới** tiếp theo của app (hãy buộc dừng/mở lại app đó nếu app đang chạy sẵn).
- Riêng nếu vừa nâng cấp chính file `zygisk/arm64-v8a.so`, cần khởi động lại (hoặc Soft-Reboot đúng quy trình) để `zygote64` nạp bản `.so` mới. **Tuyệt đối không** dùng `unzip -o` ghi đè trực tiếp file `.so` đang được `zygote64` mở trong RAM.
