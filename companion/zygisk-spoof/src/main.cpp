// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * KSU Ultimate Gaming X - Zygisk Stock-Identity Shield + Game Hardware Spoof (Zygisk API v4)
 *
 * Dual-mode Zygisk module:
 *  1) Stock-Identity Shield (MODE_SHIELD_STOCK): Isolates Google Play Services (GMS / DroidGuard),
 *     Play Store (Vending), GSF, Google Wallet, Android/OEM Settings apps, and user-selected
 *     Spoof Denylist packages back to stock properties recorded in orig_props.tsv.
 *  2) Game Hardware Spoof (MODE_GAME_HW): Strictly in-process inside enabled game processes
 *     (from games.tsv / custom_games.tsv, excluding system/Google/Settings/denylist), spoofs
 *     Chipset (android.os.Build.SOC_MODEL / SOC_MANUFACTURER / BOARD / HARDWARE, ro.soc.*,
 *     ro.board.platform, /proc/cpuinfo Hardware) and RAM (android.os.Process.getTotalMemory /
 *     getFreeMemory, sysconf, sysinfo, /proc/meminfo) without altering global HAL/driver props.
 */

#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <link.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <unistd.h>

#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "zygisk.hpp"

#ifndef __NR_memfd_create
#define __NR_memfd_create 279
#endif
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#ifndef O_TMPFILE
#define O_TMPFILE (020000000 | O_DIRECTORY)
#endif
#ifndef R_AARCH64_GLOB_DAT
#define R_AARCH64_GLOB_DAT 1025
#endif
#ifndef R_AARCH64_JUMP_SLOT
#define R_AARCH64_JUMP_SLOT 1026
#endif

#define LOG_TAG "KGX_PIShield"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace {

constexpr const char* kGlobalConfPath = "/data/adb/ksu_gaming_x/config/global.conf";
constexpr const char* kDenylistPath = "/data/adb/ksu_gaming_x/config/spoof_denylist.list";
constexpr const char* kOrigPropsPath = "/data/adb/ksu_gaming_x/state/orig_props.tsv";
constexpr const char* kActiveSpoofPath = "/data/adb/ksu_gaming_x/state/active_spoof.env";
constexpr const char* kGameHwSpoofPath = "/data/adb/ksu_gaming_x/state/game_hw_spoof.env";
constexpr const char* kSystemPropPath = "/data/adb/modules/ksu_ultimate_gaming_x/system.prop";
constexpr const char* kGamesDbPath = "/data/adb/modules/ksu_ultimate_gaming_x/data/games.tsv";
constexpr const char* kCustomGamesPath = "/data/adb/ksu_gaming_x/config/custom_games.tsv";
constexpr size_t kMaxPropEntries = 24;

enum PayloadMode : uint8_t {
    MODE_NONE = 0,
    MODE_SHIELD_STOCK = 1,
    MODE_GAME_HW = 2,
};

struct PropEntry {
    char key[48]{};
    char orig[96]{};
    char spoof[96]{};
};

struct ShieldPayload {
    uint8_t mode = MODE_NONE;
    bool active = false;
    bool chipsetActive = false;
    bool ramActive = false;
    uint32_t ramGb = 0;
    uint32_t count = 0;
    char scope[16]{};
    char pkg[128]{};
    PropEntry entries[kMaxPropEntries]{};
    char buildOrigBrand[64]{};
    char buildSpoofBrand[64]{};
    char buildOrigMfg[64]{};
    char buildSpoofMfg[64]{};
    char buildOrigModel[64]{};
    char buildSpoofModel[64]{};
    char buildOrigDevice[64]{};
    char buildSpoofDevice[64]{};
    char buildOrigProduct[64]{};
    char buildSpoofProduct[64]{};
    char chipsetPreset[32]{};
    char socModel[48]{};
    char socManufacturer[48]{};
    char boardPlatform[48]{};
    char hardware[48]{};
    char cpuinfoHardware[96]{};
};

struct ShieldConfig {
    bool safeMode = false;
    bool spoofEnabled = true;
    bool piShieldEnabled = true;
    bool excludeSettings = true;
    bool chipsetEnabled = true;
    bool ramEnabled = true;
};

ShieldPayload g_shield{};
pthread_mutex_t g_companionLock = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t g_elfPatchLock = PTHREAD_MUTEX_INITIALIZER;
std::unordered_set<uintptr_t> g_patchedBases;
thread_local bool t_inProcHook = false;

using PropGetFn = int (*)(const char*, char*);
using PropReadFn = int (*)(const prop_info*, char*, char*);
using PropCallbackFn = void (*)(void*, const char*, const char*, uint32_t);
using PropReadCbFn = void (*)(const prop_info*, PropCallbackFn, void*);
using JniSysPropGet1Fn = jstring (*)(JNIEnv*, jclass, jstring);
using JniSysPropGet2Fn = jstring (*)(JNIEnv*, jclass, jstring, jstring);
using JniProcessMemFn = jlong (*)(JNIEnv*, jclass);
using SysconfFn = long (*)(int);
using SysinfoFn = int (*)(struct sysinfo*);
using OpenFn = int (*)(const char*, int, ...);
using OpenatFn = int (*)(int, const char*, int, ...);
using Open2Fn = int (*)(const char*, int);
using Openat2Fn = int (*)(int, const char*, int);
using FopenFn = FILE* (*)(const char*, const char*);
using DlopenFn = void* (*)(const char*, int);
using AndroidDlopenExtFn = void* (*)(const char*, int, const android_dlextinfo*);

PropGetFn g_orig_prop_get = nullptr;
PropReadFn g_orig_prop_read = nullptr;
PropReadCbFn g_orig_prop_read_cb = nullptr;
JniSysPropGet1Fn g_orig_jni_get1 = nullptr;
JniSysPropGet2Fn g_orig_jni_get2 = nullptr;
JniProcessMemFn g_orig_get_total_mem = nullptr;
JniProcessMemFn g_orig_get_free_mem = nullptr;
SysconfFn g_orig_sysconf = nullptr;
SysinfoFn g_orig_sysinfo = nullptr;
OpenFn g_orig_open = nullptr;
OpenatFn g_orig_openat = nullptr;
Open2Fn g_orig_open_2 = nullptr;
Openat2Fn g_orig_openat_2 = nullptr;
FopenFn g_orig_fopen = nullptr;
DlopenFn g_orig_dlopen = nullptr;
AndroidDlopenExtFn g_orig_android_dlopen_ext = nullptr;

void safeCopy(char* dst, size_t dstLen, const std::string& src) {
    if (dstLen == 0) return;
    std::snprintf(dst, dstLen, "%s", src.c_str());
}

std::string stripQuotes(std::string s) {
    if (!s.empty() && s.back() == '\r') s.pop_back();
    if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

std::string trimLine(std::string s) {
    if (!s.empty() && s.back() == '\r') s.pop_back();
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool readExact(int fd, void* buf, size_t len) {
    auto* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool writeExact(int fd, const void* buf, size_t len) {
    const auto* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, p + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool startsWith(const std::string& s, const char* prefix) {
    size_t n = std::strlen(prefix);
    return s.size() >= n && std::memcmp(s.data(), prefix, n) == 0;
}

bool endsWith(const std::string& s, const char* suffix) {
    size_t n = std::strlen(suffix);
    return s.size() >= n && std::memcmp(s.data() + (s.size() - n), suffix, n) == 0;
}

bool containsAny(const std::string& s, const char* const* needles, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (s.find(needles[i]) != std::string::npos) return true;
    }
    return false;
}

bool isTargetGooglePkg(const std::string& basePkg) {
    return basePkg == "com.google.android.gms" ||
           startsWith(basePkg, "com.google.android.gms.") ||
           basePkg == "com.android.vending" ||
           startsWith(basePkg, "com.android.vending.") ||
           basePkg == "com.google.android.gsf" ||
           startsWith(basePkg, "com.google.android.gsf.") ||
           basePkg == "com.google.android.apps.walletnfcrel";
}

bool isSettingsPkg(const std::string& basePkg) {
    return basePkg == "com.android.settings" ||
           startsWith(basePkg, "com.android.settings.") ||
           startsWith(basePkg, "com.samsung.android.app.settings.") ||
           startsWith(basePkg, "com.samsung.android.settings.") ||
           basePkg == "com.miui.settings" ||
           basePkg == "com.oplus.settings" ||
           basePkg == "com.coloros.settings";
}

bool isSystemCriticalPkg(const std::string& basePkg) {
    return basePkg == "android" ||
           basePkg == "com.kgx.ultimate" ||
           startsWith(basePkg, "com.android.") ||
           startsWith(basePkg, "com.google.android.") ||
           startsWith(basePkg, "com.miui.") ||
           startsWith(basePkg, "com.xiaomi.") ||
           startsWith(basePkg, "com.samsung.android.") ||
           startsWith(basePkg, "com.sec.android.") ||
           startsWith(basePkg, "com.oplus.") ||
           startsWith(basePkg, "com.coloros.") ||
           startsWith(basePkg, "me.weishu.kernelsu") ||
           startsWith(basePkg, "com.rifsxd.ksunext") ||
           startsWith(basePkg, "me.bmax.apatch") ||
           startsWith(basePkg, "com.topjohnwu.magisk");
}

bool isSecuritySensitiveProp(const char* name) {
    if (!name || name[0] == '\0') return true;
    return std::strncmp(name, "ro.serialno", 11) == 0 ||
           std::strncmp(name, "ro.boot.", 8) == 0 ||
           std::strncmp(name, "ro.crypto.", 10) == 0 ||
           std::strcmp(name, "ro.debuggable") == 0 ||
           std::strcmp(name, "ro.secure") == 0 ||
           std::strcmp(name, "ro.adb.secure") == 0;
}

bool isAntiCheatLibPath(const std::string& path) {
    static constexpr const char* kSkip[] = {
        "libanogs.so",
        "libtersafe",
        "libtprt.so",
        "libace_",
        "libBugly.so",
        "libtpns",
        "libxigncode",
        "libGameGuard",
        "libnprotect",
    };
    return containsAny(path, kSkip, sizeof(kSkip) / sizeof(kSkip[0]));
}

ShieldConfig loadShieldConfig() {
    static ShieldConfig cached{};
    static time_t lastMtime = 0;
    static off_t lastSize = -1;

    struct stat st{};
    if (stat(kGlobalConfPath, &st) != 0) {
        return ShieldConfig{};
    }
    if (st.st_mtime != lastMtime || st.st_size != lastSize) {
        ShieldConfig next{};
        std::ifstream cfg(kGlobalConfPath);
        if (cfg.is_open()) {
            std::string line;
            while (std::getline(cfg, line)) {
                line = trimLine(line);
                if (line.empty() || line[0] == '#') continue;
                if (line == "SAFE_MODE=1") next.safeMode = true;
                else if (line == "SAFE_MODE=0") next.safeMode = false;
                else if (line == "SPOOF_ENABLED=0") next.spoofEnabled = false;
                else if (line == "SPOOF_ENABLED=1") next.spoofEnabled = true;
                else if (line == "PLAY_INTEGRITY_SHIELD=0") next.piShieldEnabled = false;
                else if (line == "PLAY_INTEGRITY_SHIELD=1") next.piShieldEnabled = true;
                else if (line == "SPOOF_EXCLUDE_SETTINGS=0") next.excludeSettings = false;
                else if (line == "SPOOF_EXCLUDE_SETTINGS=1") next.excludeSettings = true;
                else if (line == "SPOOF_CHIPSET_ENABLED=0") next.chipsetEnabled = false;
                else if (line == "SPOOF_CHIPSET_ENABLED=1") next.chipsetEnabled = true;
                else if (line == "SPOOF_RAM_ENABLED=0") next.ramEnabled = false;
                else if (line == "SPOOF_RAM_ENABLED=1") next.ramEnabled = true;
            }
        }
        cached = next;
        lastMtime = st.st_mtime;
        lastSize = st.st_size;
    }
    return cached;
}

bool isInUserDenylist(const std::string& basePkg) {
    static std::unordered_set<std::string> cachedSet;
    static time_t lastMtime = 0;
    static off_t lastSize = -1;

    struct stat st{};
    if (stat(kDenylistPath, &st) != 0) {
        cachedSet.clear();
        lastMtime = 0;
        lastSize = -1;
        return false;
    }
    if (st.st_mtime != lastMtime || st.st_size != lastSize) {
        std::unordered_set<std::string> nextSet;
        std::ifstream ifs(kDenylistPath);
        if (ifs.is_open()) {
            std::string line;
            while (std::getline(ifs, line)) {
                line = trimLine(line);
                if (line.empty() || line[0] == '#') continue;
                nextSet.insert(line);
            }
        }
        cachedSet.swap(nextSet);
        lastMtime = st.st_mtime;
        lastSize = st.st_size;
    }
    return cachedSet.find(basePkg) != cachedSet.end();
}

bool isTargetGamePkg(const std::string& basePkg) {
    static std::unordered_set<std::string> builtinGames;
    static time_t dbMtime = 0;
    static off_t dbSize = -1;

    static std::unordered_map<std::string, bool> customOverrides;
    static time_t custMtime = 0;
    static off_t custSize = -1;

    struct stat stDb{};
    if (stat(kGamesDbPath, &stDb) != 0) {
        builtinGames.clear();
        dbMtime = 0;
        dbSize = -1;
    } else if (stDb.st_mtime != dbMtime || stDb.st_size != dbSize) {
        std::unordered_set<std::string> nextDb;
        std::ifstream ifs(kGamesDbPath);
        if (ifs.is_open()) {
            std::string line;
            while (std::getline(ifs, line)) {
                line = trimLine(line);
                if (line.empty() || line[0] == '#') continue;
                auto tab = line.find('\t');
                if (tab == std::string::npos || tab == 0) continue;
                nextDb.insert(line.substr(0, tab));
            }
        }
        builtinGames.swap(nextDb);
        dbMtime = stDb.st_mtime;
        dbSize = stDb.st_size;
    }

    struct stat stCust{};
    if (stat(kCustomGamesPath, &stCust) != 0) {
        customOverrides.clear();
        custMtime = 0;
        custSize = -1;
    } else if (stCust.st_mtime != custMtime || stCust.st_size != custSize) {
        std::unordered_map<std::string, bool> nextCust;
        std::ifstream ifs(kCustomGamesPath);
        if (ifs.is_open()) {
            std::string line;
            while (std::getline(ifs, line)) {
                line = trimLine(line);
                if (line.empty() || line[0] == '#') continue;
                auto tab1 = line.find('\t');
                if (tab1 == std::string::npos || tab1 == 0) continue;
                std::string pkg = line.substr(0, tab1);
                auto tab2 = line.find('\t', tab1 + 1);
                std::string en = (tab2 == std::string::npos)
                    ? line.substr(tab1 + 1)
                    : line.substr(tab1 + 1, tab2 - tab1 - 1);
                nextCust[pkg] = (en == "1");
            }
        }
        customOverrides.swap(nextCust);
        custMtime = stCust.st_mtime;
        custSize = stCust.st_size;
    }

    auto it = customOverrides.find(basePkg);
    if (it != customOverrides.end()) {
        return it->second;
    }
    return builtinGames.find(basePkg) != builtinGames.end();
}

std::unordered_map<std::string, std::string> loadOrigMap() {
    std::unordered_map<std::string, std::string> m;
    std::ifstream ifs(kOrigPropsPath);
    if (!ifs.is_open()) return m;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        m[line.substr(0, tab)] = line.substr(tab + 1);
    }
    return m;
}

std::unordered_map<std::string, std::string> loadSpoofMap() {
    std::unordered_map<std::string, std::string> m;
    std::ifstream sp(kSystemPropPath);
    if (sp.is_open()) {
        std::string line;
        while (std::getline(sp, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            m[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
    if (!m.empty()) return m;

    std::ifstream env(kActiveSpoofPath);
    if (env.is_open()) {
        std::string line;
        std::string br, mf, md, dv, pr, lb;
        while (std::getline(env, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = stripQuotes(line.substr(eq + 1));
            if (k == "SPOOF_BRAND") br = v;
            else if (k == "SPOOF_MANUFACTURER") mf = v;
            else if (k == "SPOOF_MODEL") md = v;
            else if (k == "SPOOF_DEVICE") dv = v;
            else if (k == "SPOOF_PRODUCT") pr = v;
            else if (k == "SPOOF_LABEL") lb = v;
        }
        if (!br.empty()) {
            m["ro.product.brand"] = br; m["ro.product.system.brand"] = br; m["ro.product.product.brand"] = br;
        }
        if (!mf.empty()) {
            m["ro.product.manufacturer"] = mf; m["ro.product.system.manufacturer"] = mf; m["ro.product.product.manufacturer"] = mf;
        }
        if (!md.empty()) {
            m["ro.product.model"] = md; m["ro.product.system.model"] = md; m["ro.product.product.model"] = md;
        }
        if (!dv.empty()) {
            m["ro.product.device"] = dv; m["ro.product.system.device"] = dv; m["ro.product.product.device"] = dv;
        }
        if (!pr.empty()) {
            m["ro.product.name"] = pr; m["ro.build.product"] = pr; m["ro.product.system.name"] = pr; m["ro.product.product.name"] = pr;
        }
        if (!lb.empty()) {
            m["ro.product.marketname"] = lb; m["ro.vendor.oplus.market.name"] = lb;
        }
    }
    return m;
}

std::unordered_map<std::string, std::string> loadGameHwEnv() {
    std::unordered_map<std::string, std::string> m;
    std::ifstream ifs(kGameHwSpoofPath);
    if (!ifs.is_open()) return m;
    std::string line;
    while (std::getline(ifs, line)) {
        line = trimLine(line);
        if (line.empty() || line[0] == '#') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        m[line.substr(0, eq)] = stripQuotes(line.substr(eq + 1));
    }
    return m;
}

bool resolvePropOverride(const char* name, const char* currentVal, const char** outReplacement) {
    if (!g_shield.active || isSecuritySensitiveProp(name)) return false;

    if (g_shield.mode == MODE_SHIELD_STOCK) {
        for (uint32_t i = 0; i < g_shield.count && i < kMaxPropEntries; ++i) {
            const PropEntry& e = g_shield.entries[i];
            if (std::strcmp(name, e.key) == 0) {
                if (e.spoof[0] == '\0') return false;
                if (!currentVal || std::strcmp(currentVal, e.spoof) != 0) return false;
                *outReplacement = e.orig;
                return true;
            }
        }
        return false;
    }

    if (g_shield.mode == MODE_GAME_HW && g_shield.chipsetActive) {
        for (uint32_t i = 0; i < g_shield.count && i < kMaxPropEntries; ++i) {
            const PropEntry& e = g_shield.entries[i];
            if (std::strcmp(name, e.key) == 0) {
                *outReplacement = e.spoof;
                return true;
            }
        }
    }
    return false;
}

int hooked_prop_get(const char* name, char* value) {
    if (!g_orig_prop_get) {
        g_orig_prop_get = reinterpret_cast<PropGetFn>(dlsym(RTLD_DEFAULT, "__system_property_get"));
    }
    int len = g_orig_prop_get ? g_orig_prop_get(name, value) : 0;
    if (!g_shield.active || !value) return len;

    const char* replacement = nullptr;
    if (resolvePropOverride(name, value, &replacement)) {
        if (replacement && replacement[0] != '\0') {
            std::snprintf(value, PROP_VALUE_MAX, "%s", replacement);
            return static_cast<int>(std::strlen(value));
        }
        value[0] = '\0';
        return 0;
    }
    return len;
}

int hooked_prop_read(const prop_info* pi, char* name, char* value) {
    if (!g_orig_prop_read) {
        g_orig_prop_read = reinterpret_cast<PropReadFn>(dlsym(RTLD_DEFAULT, "__system_property_read"));
    }
    int len = g_orig_prop_read ? g_orig_prop_read(pi, name, value) : 0;
    if (!g_shield.active || !name || !value) return len;

    const char* replacement = nullptr;
    if (resolvePropOverride(name, value, &replacement)) {
        if (replacement && replacement[0] != '\0') {
            std::snprintf(value, PROP_VALUE_MAX, "%s", replacement);
            return static_cast<int>(std::strlen(value));
        }
        value[0] = '\0';
        return 0;
    }
    return len;
}

struct ReadCbCtx {
    PropCallbackFn user_cb;
    void* user_cookie;
};

void intercept_prop_cb(void* cookie, const char* name, const char* value, uint32_t serial) {
    auto* ctx = static_cast<ReadCbCtx*>(cookie);
    const char* replacement = nullptr;
    if (resolvePropOverride(name, value, &replacement)) {
        ctx->user_cb(ctx->user_cookie, name, replacement ? replacement : "", serial);
        return;
    }
    ctx->user_cb(ctx->user_cookie, name, value, serial);
}

void hooked_prop_read_cb(const prop_info* pi, PropCallbackFn cb, void* cookie) {
    if (!g_orig_prop_read_cb) {
        g_orig_prop_read_cb = reinterpret_cast<PropReadCbFn>(dlsym(RTLD_DEFAULT, "__system_property_read_callback"));
    }
    if (!g_orig_prop_read_cb) return;
    if (!cb || !g_shield.active) {
        g_orig_prop_read_cb(pi, cb, cookie);
        return;
    }
    ReadCbCtx ctx{cb, cookie};
    g_orig_prop_read_cb(pi, intercept_prop_cb, &ctx);
}

jstring maybeReplaceJniProp(JNIEnv* env, jstring jkey, jstring res, jstring fallback) {
    if (!g_shield.active || !jkey) return res;

    const char* keyStr = env->GetStringUTFChars(jkey, nullptr);
    const char* valStr = res ? env->GetStringUTFChars(res, nullptr) : nullptr;
    const char* replacement = nullptr;
    bool replaced = false;
    if (keyStr) {
        replaced = resolvePropOverride(keyStr, valStr ? valStr : "", &replacement);
    }
    if (keyStr) env->ReleaseStringUTFChars(jkey, keyStr);
    if (valStr && res) env->ReleaseStringUTFChars(res, valStr);

    if (!replaced) return res;
    if (res && (!fallback || !env->IsSameObject(res, fallback))) {
        env->DeleteLocalRef(res);
    }
    if (replacement && replacement[0] != '\0') {
        jstring out = env->NewStringUTF(replacement);
        if (env->ExceptionCheck()) env->ExceptionClear();
        return out;
    }
    if (fallback) return fallback;
    jstring empty = env->NewStringUTF("");
    if (env->ExceptionCheck()) env->ExceptionClear();
    return empty;
}

jstring hooked_jni_get1(JNIEnv* env, jclass cls, jstring jkey) {
    jstring res = g_orig_jni_get1 ? g_orig_jni_get1(env, cls, jkey) : nullptr;
    return maybeReplaceJniProp(env, jkey, res, nullptr);
}

jstring hooked_jni_get2(JNIEnv* env, jclass cls, jstring jkey, jstring jdef) {
    jstring res = g_orig_jni_get2 ? g_orig_jni_get2(env, cls, jkey, jdef) : jdef;
    return maybeReplaceJniProp(env, jkey, res, jdef);
}

jlong hooked_jni_get_total_memory(JNIEnv* env, jclass cls) {
    jlong realTotal = g_orig_get_total_mem ? g_orig_get_total_mem(env, cls) : 0;
    if (!g_shield.active || g_shield.mode != MODE_GAME_HW || !g_shield.ramActive || g_shield.ramGb == 0) {
        return realTotal;
    }
    jlong targetTotal = static_cast<jlong>(g_shield.ramGb) * 1024LL * 1024LL * 1024LL;
    return (realTotal > targetTotal) ? realTotal : targetTotal;
}

jlong hooked_jni_get_free_memory(JNIEnv* env, jclass cls) {
    jlong realFree = g_orig_get_free_mem ? g_orig_get_free_mem(env, cls) : 0;
    if (!g_shield.active || g_shield.mode != MODE_GAME_HW || !g_shield.ramActive || g_shield.ramGb == 0) {
        return realFree;
    }
    jlong realTotal = g_orig_get_total_mem ? g_orig_get_total_mem(env, cls) : 0;
    jlong targetTotal = static_cast<jlong>(g_shield.ramGb) * 1024LL * 1024LL * 1024LL;
    if (realTotal <= 0 || targetTotal <= realTotal || realFree <= 0) {
        return realFree;
    }
    double ratio = static_cast<double>(realFree) / static_cast<double>(realTotal);
    if (ratio > 0.85) ratio = 0.85;
    jlong scaled = static_cast<jlong>(ratio * static_cast<double>(targetTotal));
    return (scaled > realFree) ? scaled : realFree;
}

int registerJniSysPropsHooks(zygisk::Api* api, JNIEnv* env) {
    JNINativeMethod methods[] = {
        {"native_get", "(Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(hooked_jni_get1)},
        {"native_get", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(hooked_jni_get2)},
    };
    api->hookJniNativeMethods(env, "android/os/SystemProperties", methods, 2);
    if (env->ExceptionCheck()) env->ExceptionClear();

    int hooked = 0;
    if (methods[0].fnPtr && methods[0].fnPtr != reinterpret_cast<void*>(hooked_jni_get1)) {
        g_orig_jni_get1 = reinterpret_cast<JniSysPropGet1Fn>(methods[0].fnPtr);
        hooked++;
    }
    if (methods[1].fnPtr && methods[1].fnPtr != reinterpret_cast<void*>(hooked_jni_get2)) {
        g_orig_jni_get2 = reinterpret_cast<JniSysPropGet2Fn>(methods[1].fnPtr);
        hooked++;
    }
    return hooked;
}

int registerJniProcessHooks(zygisk::Api* api, JNIEnv* env) {
    JNINativeMethod methods[] = {
        {"getTotalMemory", "()J", reinterpret_cast<void*>(hooked_jni_get_total_memory)},
        {"getFreeMemory", "()J", reinterpret_cast<void*>(hooked_jni_get_free_memory)},
    };
    api->hookJniNativeMethods(env, "android/os/Process", methods, 2);
    if (env->ExceptionCheck()) env->ExceptionClear();

    int hooked = 0;
    if (methods[0].fnPtr && methods[0].fnPtr != reinterpret_cast<void*>(hooked_jni_get_total_memory)) {
        g_orig_get_total_mem = reinterpret_cast<JniProcessMemFn>(methods[0].fnPtr);
        hooked++;
    }
    if (methods[1].fnPtr && methods[1].fnPtr != reinterpret_cast<void*>(hooked_jni_get_free_memory)) {
        g_orig_get_free_mem = reinterpret_cast<JniProcessMemFn>(methods[1].fnPtr);
        hooked++;
    }
    return hooked;
}

void restoreBuildFieldIfSpoofed(JNIEnv* env, jclass buildCls, const char* fieldName,
                                const char* spoofExpected, const char* origReal) {
    if (!spoofExpected || spoofExpected[0] == '\0' || !origReal || origReal[0] == '\0') return;
    if (std::strcmp(spoofExpected, origReal) == 0) return;

    jfieldID fid = env->GetStaticFieldID(buildCls, fieldName, "Ljava/lang/String;");
    if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
    if (!fid) return;

    auto curObj = static_cast<jstring>(env->GetStaticObjectField(buildCls, fid));
    if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
    if (!curObj) return;

    const char* curStr = env->GetStringUTFChars(curObj, nullptr);
    bool matchesSpoof = curStr && (std::strcmp(curStr, spoofExpected) == 0);
    if (curStr) env->ReleaseStringUTFChars(curObj, curStr);
    env->DeleteLocalRef(curObj);

    if (!matchesSpoof) return;

    jstring jval = env->NewStringUTF(origReal);
    if (!jval) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->SetStaticObjectField(buildCls, fid, jval);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(jval);
}

void setBuildStringField(JNIEnv* env, jclass buildCls, const char* fieldName, const char* val) {
    if (!val || val[0] == '\0') return;
    jfieldID fid = env->GetStaticFieldID(buildCls, fieldName, "Ljava/lang/String;");
    if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
    if (!fid) return;

    jstring jval = env->NewStringUTF(val);
    if (!jval) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->SetStaticObjectField(buildCls, fid, jval);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(jval);
}

long hooked_sysconf(int name) {
    if (!g_orig_sysconf) {
        g_orig_sysconf = reinterpret_cast<SysconfFn>(dlsym(RTLD_DEFAULT, "sysconf"));
    }
    long realVal = g_orig_sysconf ? g_orig_sysconf(name) : -1;
    if (!g_shield.active || g_shield.mode != MODE_GAME_HW || !g_shield.ramActive || g_shield.ramGb == 0) {
        return realVal;
    }
    if (name != _SC_PHYS_PAGES && name != _SC_AVPHYS_PAGES) {
        return realVal;
    }
    long pageSize = g_orig_sysconf ? g_orig_sysconf(_SC_PAGESIZE) : getpagesize();
    if (pageSize <= 0) pageSize = 4096;
    uint64_t targetBytes = static_cast<uint64_t>(g_shield.ramGb) * 1024ULL * 1024ULL * 1024ULL;
    long targetPages = static_cast<long>(targetBytes / static_cast<uint64_t>(pageSize));
    if (name == _SC_PHYS_PAGES) {
        return (realVal > targetPages) ? realVal : targetPages;
    }
    long realPhys = g_orig_sysconf ? g_orig_sysconf(_SC_PHYS_PAGES) : 0;
    if (realPhys <= 0 || targetPages <= realPhys || realVal <= 0) {
        return realVal;
    }
    double ratio = static_cast<double>(realVal) / static_cast<double>(realPhys);
    if (ratio > 0.85) ratio = 0.85;
    long scaled = static_cast<long>(ratio * static_cast<double>(targetPages));
    return (scaled > realVal) ? scaled : realVal;
}

int hooked_sysinfo(struct sysinfo* info) {
    if (!g_orig_sysinfo) {
        g_orig_sysinfo = reinterpret_cast<SysinfoFn>(dlsym(RTLD_DEFAULT, "sysinfo"));
    }
    int rc = g_orig_sysinfo ? g_orig_sysinfo(info) : -1;
    if (rc != 0 || !info) return rc;
    if (!g_shield.active || g_shield.mode != MODE_GAME_HW || !g_shield.ramActive || g_shield.ramGb == 0) {
        return rc;
    }
    uint64_t unit = (info->mem_unit > 0) ? static_cast<uint64_t>(info->mem_unit) : 1ULL;
    uint64_t realTotalBytes = static_cast<uint64_t>(info->totalram) * unit;
    uint64_t targetBytes = static_cast<uint64_t>(g_shield.ramGb) * 1024ULL * 1024ULL * 1024ULL;
    if (targetBytes <= realTotalBytes) {
        return rc;
    }
    uint64_t targetTotalUnits = targetBytes / unit;
    double ratio = (realTotalBytes > 0)
        ? (static_cast<double>(info->freeram) * static_cast<double>(unit) / static_cast<double>(realTotalBytes))
        : 0.35;
    if (ratio > 0.85) ratio = 0.85;
    uint64_t scaledFreeUnits = static_cast<uint64_t>(ratio * static_cast<double>(targetTotalUnits));
    info->totalram = static_cast<unsigned long>(targetTotalUnits);
    if (scaledFreeUnits > info->freeram) {
        info->freeram = static_cast<unsigned long>(scaledFreeUnits);
    }
    return rc;
}

bool readRawFile(const char* path, std::string& out) {
    int fd = static_cast<int>(syscall(__NR_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC, 0));
    if (fd < 0) return false;
    out.clear();
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (n == 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() > 512 * 1024) break;
    }
    close(fd);
    return !out.empty();
}

uint64_t parseProcKbValue(const std::string& line, size_t colonPos) {
    const char* p = line.c_str() + colonPos + 1;
    while (*p == ' ' || *p == '\t') ++p;
    if (!std::isdigit(static_cast<unsigned char>(*p))) return 0;
    return std::strtoull(p, nullptr, 10);
}

bool synthesizeMeminfo(std::string& out) {
    std::string raw;
    if (!readRawFile("/proc/meminfo", raw)) return false;

    uint64_t realTotalKb = 0;
    uint64_t realFreeKb = 0;
    uint64_t realAvailKb = 0;

    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        if (startsWith(line, "MemTotal:")) {
            realTotalKb = parseProcKbValue(line, 8);
        } else if (startsWith(line, "MemFree:")) {
            realFreeKb = parseProcKbValue(line, 7);
        } else if (startsWith(line, "MemAvailable:")) {
            realAvailKb = parseProcKbValue(line, 12);
        }
    }

    uint64_t targetKb = static_cast<uint64_t>(g_shield.ramGb) * 1024ULL * 1024ULL;
    if (targetKb <= realTotalKb || targetKb == 0) return false;

    double availRatio = (realTotalKb > 0 && realAvailKb > 0)
        ? (static_cast<double>(realAvailKb) / static_cast<double>(realTotalKb))
        : 0.40;
    if (availRatio > 0.85) availRatio = 0.85;
    double freeRatio = (realTotalKb > 0 && realFreeKb > 0)
        ? (static_cast<double>(realFreeKb) / static_cast<double>(realTotalKb))
        : 0.12;
    if (freeRatio > availRatio) freeRatio = availRatio;

    uint64_t newAvailKb = static_cast<uint64_t>(availRatio * static_cast<double>(targetKb));
    uint64_t newFreeKb = static_cast<uint64_t>(freeRatio * static_cast<double>(targetKb));
    if (newAvailKb < realAvailKb) newAvailKb = realAvailKb;
    if (newFreeKb < realFreeKb) newFreeKb = realFreeKb;
    if (newAvailKb > (targetKb * 85ULL) / 100ULL) newAvailKb = (targetKb * 85ULL) / 100ULL;
    if (newFreeKb > newAvailKb) newFreeKb = newAvailKb;

    std::string built;
    built.reserve(raw.size() + 64);
    std::istringstream iss2(raw);
    char fmtBuf[96];
    while (std::getline(iss2, line)) {
        if (startsWith(line, "MemTotal:")) {
            std::snprintf(fmtBuf, sizeof(fmtBuf), "MemTotal:       %8llu kB",
                          static_cast<unsigned long long>(targetKb));
            built.append(fmtBuf);
        } else if (startsWith(line, "MemFree:")) {
            std::snprintf(fmtBuf, sizeof(fmtBuf), "MemFree:        %8llu kB",
                          static_cast<unsigned long long>(newFreeKb));
            built.append(fmtBuf);
        } else if (startsWith(line, "MemAvailable:")) {
            std::snprintf(fmtBuf, sizeof(fmtBuf), "MemAvailable:   %8llu kB",
                          static_cast<unsigned long long>(newAvailKb));
            built.append(fmtBuf);
        } else {
            built.append(line);
        }
        built.push_back('\n');
    }
    out.swap(built);
    return !out.empty();
}

bool synthesizeCpuinfo(std::string& out) {
    if (g_shield.cpuinfoHardware[0] == '\0') return false;
    std::string raw;
    if (!readRawFile("/proc/cpuinfo", raw)) return false;

    std::string built;
    built.reserve(raw.size() + 96);
    bool replacedHw = false;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        bool isHwLine = false;
        if (startsWith(line, "Hardware")) {
            size_t pos = 8;
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
            if (pos < line.size() && line[pos] == ':') isHwLine = true;
        }
        if (isHwLine) {
            built.append("Hardware\t: ");
            built.append(g_shield.cpuinfoHardware);
            replacedHw = true;
        } else {
            built.append(line);
        }
        built.push_back('\n');
    }
    if (!replacedHw) {
        built.append("Hardware\t: ");
        built.append(g_shield.cpuinfoHardware);
        built.push_back('\n');
    }
    out.swap(built);
    return !out.empty();
}

int createVirtualReadFd(const std::string& content, int flags) {
    unsigned int mfdFlags = (flags & O_CLOEXEC) ? MFD_CLOEXEC : 0U;
    int fd = static_cast<int>(syscall(__NR_memfd_create, "kgx_proc", mfdFlags));
    if (fd >= 0) {
        if (writeExact(fd, content.data(), content.size()) && lseek(fd, 0, SEEK_SET) == 0) {
            return fd;
        }
        close(fd);
    }

    if (content.size() <= 32768) {
        int pfd[2]{-1, -1};
        if (pipe2(pfd, (flags & O_CLOEXEC) ? O_CLOEXEC : 0) == 0) {
            bool ok = writeExact(pfd[1], content.data(), content.size());
            close(pfd[1]);
            if (ok) return pfd[0];
            close(pfd[0]);
        }
    }
    return -1;
}

int maybeOpenVirtualProcFile(const char* path, int flags) {
    if (t_inProcHook || !g_shield.active || g_shield.mode != MODE_GAME_HW) return -1;
    if ((flags & O_ACCMODE) != O_RDONLY) return -1;
    if (!path || path[0] != '/' || path[1] != 'p') return -1;

    bool wantMeminfo = g_shield.ramActive && g_shield.ramGb > 0 && std::strcmp(path, "/proc/meminfo") == 0;
    bool wantCpuinfo = g_shield.chipsetActive && g_shield.cpuinfoHardware[0] != '\0' &&
                       std::strcmp(path, "/proc/cpuinfo") == 0;
    if (!wantMeminfo && !wantCpuinfo) return -1;

    t_inProcHook = true;
    std::string content;
    bool ok = wantMeminfo ? synthesizeMeminfo(content) : synthesizeCpuinfo(content);
    int vfd = ok ? createVirtualReadFd(content, flags) : -1;
    t_inProcHook = false;
    return vfd;
}

int hooked_open(const char* path, int flags, ...) {
    mode_t mode = 0;
    bool hasMode = (flags & (O_CREAT | O_TMPFILE)) != 0;
    if (hasMode) {
        va_list ap;
        va_start(ap, flags);
        mode = static_cast<mode_t>(va_arg(ap, unsigned int));
        va_end(ap);
    }
    int vfd = maybeOpenVirtualProcFile(path, flags);
    if (vfd >= 0) return vfd;
    if (!g_orig_open) {
        g_orig_open = reinterpret_cast<OpenFn>(dlsym(RTLD_DEFAULT, "open"));
    }
    if (!g_orig_open) {
        errno = ENOSYS;
        return -1;
    }
    return hasMode ? g_orig_open(path, flags, mode) : g_orig_open(path, flags);
}

int hooked_openat(int dirfd, const char* path, int flags, ...) {
    mode_t mode = 0;
    bool hasMode = (flags & (O_CREAT | O_TMPFILE)) != 0;
    if (hasMode) {
        va_list ap;
        va_start(ap, flags);
        mode = static_cast<mode_t>(va_arg(ap, unsigned int));
        va_end(ap);
    }
    if (dirfd == AT_FDCWD || (path && path[0] == '/')) {
        int vfd = maybeOpenVirtualProcFile(path, flags);
        if (vfd >= 0) return vfd;
    }
    if (!g_orig_openat) {
        g_orig_openat = reinterpret_cast<OpenatFn>(dlsym(RTLD_DEFAULT, "openat"));
    }
    if (!g_orig_openat) {
        errno = ENOSYS;
        return -1;
    }
    return hasMode ? g_orig_openat(dirfd, path, flags, mode) : g_orig_openat(dirfd, path, flags);
}

int hooked_open_2(const char* path, int flags) {
    int vfd = maybeOpenVirtualProcFile(path, flags);
    if (vfd >= 0) return vfd;
    if (!g_orig_open_2) {
        g_orig_open_2 = reinterpret_cast<Open2Fn>(dlsym(RTLD_DEFAULT, "__open_2"));
    }
    if (!g_orig_open_2) {
        errno = ENOSYS;
        return -1;
    }
    return g_orig_open_2(path, flags);
}

int hooked_openat_2(int dirfd, const char* path, int flags) {
    if (dirfd == AT_FDCWD || (path && path[0] == '/')) {
        int vfd = maybeOpenVirtualProcFile(path, flags);
        if (vfd >= 0) return vfd;
    }
    if (!g_orig_openat_2) {
        g_orig_openat_2 = reinterpret_cast<Openat2Fn>(dlsym(RTLD_DEFAULT, "__openat_2"));
    }
    if (!g_orig_openat_2) {
        errno = ENOSYS;
        return -1;
    }
    return g_orig_openat_2(dirfd, path, flags);
}

bool isReadOnlyFopenMode(const char* mode) {
    if (!mode || mode[0] != 'r') return false;
    for (const char* p = mode + 1; *p != '\0'; ++p) {
        if (*p == '+') return false;
    }
    return true;
}

FILE* hooked_fopen(const char* path, const char* mode) {
    if (isReadOnlyFopenMode(mode)) {
        int vfd = maybeOpenVirtualProcFile(path, O_RDONLY | O_CLOEXEC);
        if (vfd >= 0) {
            FILE* fp = fdopen(vfd, mode);
            if (fp) return fp;
            close(vfd);
        }
    }
    if (!g_orig_fopen) {
        g_orig_fopen = reinterpret_cast<FopenFn>(dlsym(RTLD_DEFAULT, "fopen"));
    }
    return g_orig_fopen ? g_orig_fopen(path, mode) : nullptr;
}

void* hooked_dlopen(const char* filename, int flags);
void* hooked_android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* extinfo);

void* resolveGameHwHookForSymbol(const char* sym) {
    if (!sym) return nullptr;
    if (std::strcmp(sym, "dlopen") == 0) return reinterpret_cast<void*>(hooked_dlopen);
    if (std::strcmp(sym, "android_dlopen_ext") == 0) return reinterpret_cast<void*>(hooked_android_dlopen_ext);
    if (g_shield.chipsetActive) {
        if (std::strcmp(sym, "__system_property_get") == 0) return reinterpret_cast<void*>(hooked_prop_get);
        if (std::strcmp(sym, "__system_property_read") == 0) return reinterpret_cast<void*>(hooked_prop_read);
        if (std::strcmp(sym, "__system_property_read_callback") == 0) return reinterpret_cast<void*>(hooked_prop_read_cb);
    }
    if (g_shield.ramActive) {
        if (std::strcmp(sym, "sysconf") == 0) return reinterpret_cast<void*>(hooked_sysconf);
        if (std::strcmp(sym, "sysinfo") == 0) return reinterpret_cast<void*>(hooked_sysinfo);
    }
    if (std::strcmp(sym, "open") == 0) return reinterpret_cast<void*>(hooked_open);
    if (std::strcmp(sym, "openat") == 0) return reinterpret_cast<void*>(hooked_openat);
    if (std::strcmp(sym, "__open_2") == 0) return reinterpret_cast<void*>(hooked_open_2);
    if (std::strcmp(sym, "__openat_2") == 0) return reinterpret_cast<void*>(hooked_openat_2);
    if (std::strcmp(sym, "fopen") == 0) return reinterpret_cast<void*>(hooked_fopen);
    return nullptr;
}

uintptr_t resolveDynPtr(uintptr_t base, ElfW(Addr) val, uintptr_t minVaddr, uintptr_t maxVaddr) {
    if (val == 0 || maxVaddr <= minVaddr) return 0;
    if (val >= minVaddr && val < maxVaddr) {
        return base + static_cast<uintptr_t>(val);
    }
    uintptr_t p = static_cast<uintptr_t>(val);
    if (p >= base + minVaddr && p < base + maxVaddr) {
        return p;
    }
    return 0;
}

int getPageProt(uintptr_t pageAddr, int* outProt) {
    std::ifstream maps("/proc/self/maps");
    if (!maps.is_open()) return -1;
    std::string line;
    while (std::getline(maps, line)) {
        uintptr_t start = 0, end = 0;
        char perms[8]{};
        if (std::sscanf(line.c_str(), "%lx-%lx %4s", &start, &end, perms) != 3) continue;
        if (pageAddr >= start && pageAddr < end) {
            int prot = 0;
            if (perms[0] == 'r') prot |= PROT_READ;
            if (perms[1] == 'w') prot |= PROT_WRITE;
            if (perms[2] == 'x') prot |= PROT_EXEC;
            *outProt = prot;
            return 0;
        }
    }
    return -1;
}

void patchRelocRange(uintptr_t base, uintptr_t minVaddr, uintptr_t maxVaddr,
                     const ElfW(Rela)* relaArr, size_t relaBytes,
                     const ElfW(Sym)* symtab, size_t syment,
                     const char* strtab, size_t strsz, size_t pageSize) {
    if (!relaArr || relaBytes < sizeof(ElfW(Rela)) || !symtab || !strtab || strsz == 0) return;
    size_t count = relaBytes / sizeof(ElfW(Rela));
    uintptr_t modLo = base + minVaddr;
    uintptr_t modHi = base + maxVaddr;

    for (size_t i = 0; i < count; ++i) {
        const ElfW(Rela)& r = relaArr[i];
        uint32_t rtype = ELF64_R_TYPE(r.r_info);
        if (rtype != R_AARCH64_JUMP_SLOT && rtype != R_AARCH64_GLOB_DAT) continue;
        if (r.r_offset < minVaddr || r.r_offset + sizeof(void*) > maxVaddr) continue;

        uint32_t symIdx = ELF64_R_SYM(r.r_info);
        uintptr_t symAddr = reinterpret_cast<uintptr_t>(symtab) + static_cast<size_t>(symIdx) * syment;
        if (symAddr < modLo || symAddr + sizeof(ElfW(Sym)) > modHi) continue;

        const auto* sym = reinterpret_cast<const ElfW(Sym)*>(symAddr);
        if (sym->st_name == 0 || sym->st_name >= strsz) continue;

        const char* symName = strtab + sym->st_name;
        void* hookFn = resolveGameHwHookForSymbol(symName);
        if (!hookFn) continue;

        uintptr_t slotAddr = base + static_cast<uintptr_t>(r.r_offset);
        auto** slotPtr = reinterpret_cast<void**>(slotAddr);
        void* cur = __atomic_load_n(slotPtr, __ATOMIC_RELAXED);
        if (cur == hookFn) continue;

        uintptr_t pageStart = slotAddr & ~(pageSize - 1);
        int origProt = PROT_READ;
        if (getPageProt(pageStart, &origProt) != 0) origProt = PROT_READ;

        bool needRestore = (origProt & PROT_WRITE) == 0;
        if (needRestore && mprotect(reinterpret_cast<void*>(pageStart), pageSize, origProt | PROT_WRITE) != 0) {
            continue;
        }
        __atomic_store_n(slotPtr, hookFn, __ATOMIC_SEQ_CST);
        if (needRestore) {
            mprotect(reinterpret_cast<void*>(pageStart), pageSize, origProt);
        }
    }
}

void patchElfObject(const struct dl_phdr_info* info) {
    if (!info || !info->dlpi_name || info->dlpi_name[0] == '\0') return;
    std::string path(info->dlpi_name);
    if (path.find("/data/app/") == std::string::npos || !endsWith(path, ".so")) return;
    if (isAntiCheatLibPath(path)) return;

    uintptr_t base = static_cast<uintptr_t>(info->dlpi_addr);
    if (base == 0 || g_patchedBases.find(base) != g_patchedBases.end()) return;

    uintptr_t minVaddr = UINTPTR_MAX;
    uintptr_t maxVaddr = 0;
    const ElfW(Dyn)* dyn = nullptr;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr)& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_LOAD) {
            if (ph.p_vaddr < minVaddr) minVaddr = ph.p_vaddr;
            if (ph.p_vaddr + ph.p_memsz > maxVaddr) maxVaddr = ph.p_vaddr + ph.p_memsz;
        } else if (ph.p_type == PT_DYNAMIC) {
            dyn = reinterpret_cast<const ElfW(Dyn)*>(base + ph.p_vaddr);
        }
    }
    if (!dyn || minVaddr >= maxVaddr) return;

    uintptr_t symtabPtr = 0, strtabPtr = 0, strsz = 0, syment = sizeof(ElfW(Sym));
    uintptr_t jmprelPtr = 0, pltrelsz = 0, pltrel = 0;
    uintptr_t relaPtr = 0, relasz = 0;

    for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; ++d) {
        switch (d->d_tag) {
            case DT_SYMTAB: symtabPtr = d->d_un.d_ptr; break;
            case DT_STRTAB: strtabPtr = d->d_un.d_ptr; break;
            case DT_STRSZ: strsz = d->d_un.d_val; break;
            case DT_SYMENT: if (d->d_un.d_val >= sizeof(ElfW(Sym))) syment = d->d_un.d_val; break;
            case DT_JMPREL: jmprelPtr = d->d_un.d_ptr; break;
            case DT_PLTRELSZ: pltrelsz = d->d_un.d_val; break;
            case DT_PLTREL: pltrel = d->d_un.d_val; break;
            case DT_RELA: relaPtr = d->d_un.d_ptr; break;
            case DT_RELASZ: relasz = d->d_un.d_val; break;
            default: break;
        }
    }

    uintptr_t symAddr = resolveDynPtr(base, static_cast<ElfW(Addr)>(symtabPtr), minVaddr, maxVaddr);
    uintptr_t strAddr = resolveDynPtr(base, static_cast<ElfW(Addr)>(strtabPtr), minVaddr, maxVaddr);
    if (!symAddr || !strAddr || strsz == 0) return;
    if (strAddr + strsz > base + maxVaddr) {
        strsz = (base + maxVaddr) - strAddr;
    }

    const auto* symtab = reinterpret_cast<const ElfW(Sym)*>(symAddr);
    const char* strtab = reinterpret_cast<const char*>(strAddr);
    long psize = g_orig_sysconf ? g_orig_sysconf(_SC_PAGESIZE) : getpagesize();
    size_t pageSize = (psize > 0) ? static_cast<size_t>(psize) : 4096U;

    if (jmprelPtr && pltrelsz && pltrel == DT_RELA) {
        uintptr_t jAddr = resolveDynPtr(base, static_cast<ElfW(Addr)>(jmprelPtr), minVaddr, maxVaddr);
        if (jAddr) {
            size_t avail = (base + maxVaddr) - jAddr;
            if (pltrelsz <= avail) {
                patchRelocRange(base, minVaddr, maxVaddr,
                                reinterpret_cast<const ElfW(Rela)*>(jAddr), pltrelsz,
                                symtab, syment, strtab, strsz, pageSize);
            }
        }
    }
    if (relaPtr && relasz) {
        uintptr_t rAddr = resolveDynPtr(base, static_cast<ElfW(Addr)>(relaPtr), minVaddr, maxVaddr);
        if (rAddr) {
            size_t avail = (base + maxVaddr) - rAddr;
            if (relasz <= avail) {
                patchRelocRange(base, minVaddr, maxVaddr,
                                reinterpret_cast<const ElfW(Rela)*>(rAddr), relasz,
                                symtab, syment, strtab, strsz, pageSize);
            }
        }
    }
    g_patchedBases.insert(base);
}

int dlIterCallback(struct dl_phdr_info* info, size_t /*size*/, void* /*data*/) {
    patchElfObject(info);
    return 0;
}

void patchLoadedGameElfs() {
    if (!g_shield.active || g_shield.mode != MODE_GAME_HW) return;
    pthread_mutex_lock(&g_elfPatchLock);
    dl_iterate_phdr(dlIterCallback, nullptr);
    pthread_mutex_unlock(&g_elfPatchLock);
}

void* hooked_dlopen(const char* filename, int flags) {
    if (!g_orig_dlopen) {
        g_orig_dlopen = reinterpret_cast<DlopenFn>(dlsym(RTLD_DEFAULT, "dlopen"));
    }
    void* handle = g_orig_dlopen ? g_orig_dlopen(filename, flags) : nullptr;
    if (handle && filename && g_shield.active && g_shield.mode == MODE_GAME_HW) {
        patchLoadedGameElfs();
    }
    return handle;
}

void* hooked_android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* extinfo) {
    if (!g_orig_android_dlopen_ext) {
        g_orig_android_dlopen_ext = reinterpret_cast<AndroidDlopenExtFn>(dlsym(RTLD_DEFAULT, "android_dlopen_ext"));
    }
    void* handle = g_orig_android_dlopen_ext ? g_orig_android_dlopen_ext(filename, flags, extinfo) : nullptr;
    if (handle && filename && g_shield.active && g_shield.mode == MODE_GAME_HW) {
        patchLoadedGameElfs();
    }
    return handle;
}

void snapshotOrigLibcFns() {
    g_orig_prop_get = reinterpret_cast<PropGetFn>(dlsym(RTLD_DEFAULT, "__system_property_get"));
    g_orig_prop_read = reinterpret_cast<PropReadFn>(dlsym(RTLD_DEFAULT, "__system_property_read"));
    g_orig_prop_read_cb = reinterpret_cast<PropReadCbFn>(dlsym(RTLD_DEFAULT, "__system_property_read_callback"));
    g_orig_sysconf = reinterpret_cast<SysconfFn>(dlsym(RTLD_DEFAULT, "sysconf"));
    g_orig_sysinfo = reinterpret_cast<SysinfoFn>(dlsym(RTLD_DEFAULT, "sysinfo"));
    g_orig_open = reinterpret_cast<OpenFn>(dlsym(RTLD_DEFAULT, "open"));
    g_orig_openat = reinterpret_cast<OpenatFn>(dlsym(RTLD_DEFAULT, "openat"));
    g_orig_open_2 = reinterpret_cast<Open2Fn>(dlsym(RTLD_DEFAULT, "__open_2"));
    g_orig_openat_2 = reinterpret_cast<Openat2Fn>(dlsym(RTLD_DEFAULT, "__openat_2"));
    g_orig_fopen = reinterpret_cast<FopenFn>(dlsym(RTLD_DEFAULT, "fopen"));
    g_orig_dlopen = reinterpret_cast<DlopenFn>(dlsym(RTLD_DEFAULT, "dlopen"));
    g_orig_android_dlopen_ext = reinterpret_cast<AndroidDlopenExtFn>(dlsym(RTLD_DEFAULT, "android_dlopen_ext"));
}

bool parseMapDevInode(const std::string& line, dev_t* outDev, ino_t* outInode, std::string* outPath) {
    std::istringstream iss(line);
    std::string addr, perms, offset, devStr, path;
    unsigned long long inode = 0;
    if (!(iss >> addr >> perms >> offset >> devStr >> inode)) return false;
    std::getline(iss >> std::ws, path);
    if (inode == 0 || path.empty()) return false;
    if (perms.find('x') == std::string::npos) return false;
    if (!endsWith(path, ".so")) return false;
    if (path.find("/libc.so") != std::string::npos ||
        path.find("/libdl.so") != std::string::npos ||
        path.find("/linker") != std::string::npos ||
        path.find("arm64-v8a.so") != std::string::npos) {
        return false;
    }

    unsigned int maj = 0, min = 0;
    if (std::sscanf(devStr.c_str(), "%x:%x", &maj, &min) != 2) return false;
    dev_t dev = static_cast<dev_t>(((maj & 0xff) << 8) | (min & 0xff) | ((maj & ~0xffULL) << 12) | ((min & ~0xffULL) << 20));
    struct stat st{};
    if (stat(path.c_str(), &st) == 0) {
        dev = st.st_dev;
        inode = st.st_ino;
    }
    *outDev = dev;
    *outInode = static_cast<ino_t>(inode);
    *outPath = std::move(path);
    return true;
}

void registerPltHooksForShield(zygisk::Api* api) {
    static constexpr const char* kTargetLibs[] = {
        "/libandroid_runtime.so",
        "/libbase.so",
        "/libbinder.so",
        "/libcutils.so",
        "/libutils.so",
        "/libart.so",
        "/data/app/",
        "droidguard",
        "conscrypt",
        "gms",
        "vending",
    };

    std::ifstream maps("/proc/self/maps");
    if (!maps.is_open()) return;

    std::unordered_set<uint64_t> seen;
    std::string line;
    while (std::getline(maps, line)) {
        dev_t dev = 0;
        ino_t inode = 0;
        std::string path;
        if (!parseMapDevInode(line, &dev, &inode, &path)) continue;
        if (!containsAny(path, kTargetLibs, sizeof(kTargetLibs) / sizeof(kTargetLibs[0]))) continue;

        uint64_t key = (static_cast<uint64_t>(dev) << 32) ^ static_cast<uint64_t>(inode);
        if (!seen.insert(key).second) continue;

        api->pltHookRegister(dev, inode, "__system_property_get",
                             reinterpret_cast<void*>(hooked_prop_get), nullptr);
        api->pltHookRegister(dev, inode, "__system_property_read",
                             reinterpret_cast<void*>(hooked_prop_read), nullptr);
        api->pltHookRegister(dev, inode, "__system_property_read_callback",
                             reinterpret_cast<void*>(hooked_prop_read_cb), nullptr);
    }
    api->pltHookCommit();
}

void registerPltHooksForGameHw(zygisk::Api* api) {
    static constexpr const char* kProcLibs[] = {
        "/libjavacore.so",
        "/libopenjdk.so",
        "/libandroid_runtime.so",
    };
    static constexpr const char* kLoaderLibs[] = {
        "/libnativeloader.so",
        "/libart.so",
    };

    std::ifstream maps("/proc/self/maps");
    if (!maps.is_open()) return;

    std::unordered_set<uint64_t> seen;
    std::string line;
    while (std::getline(maps, line)) {
        dev_t dev = 0;
        ino_t inode = 0;
        std::string path;
        if (!parseMapDevInode(line, &dev, &inode, &path)) continue;

        bool isDataApp = (path.find("/data/app/") != std::string::npos) && !isAntiCheatLibPath(path);
        bool isProcLib = containsAny(path, kProcLibs, sizeof(kProcLibs) / sizeof(kProcLibs[0]));
        bool isLoaderLib = containsAny(path, kLoaderLibs, sizeof(kLoaderLibs) / sizeof(kLoaderLibs[0]));
        if (!isDataApp && !isProcLib && !isLoaderLib) continue;

        uint64_t key = (static_cast<uint64_t>(dev) << 32) ^ static_cast<uint64_t>(inode);
        if (!seen.insert(key).second) continue;

        if (isLoaderLib || isDataApp) {
            api->pltHookRegister(dev, inode, "dlopen",
                                 reinterpret_cast<void*>(hooked_dlopen), nullptr);
            api->pltHookRegister(dev, inode, "android_dlopen_ext",
                                 reinterpret_cast<void*>(hooked_android_dlopen_ext), nullptr);
        }
        if (isProcLib || isDataApp) {
            if (g_shield.ramActive) {
                api->pltHookRegister(dev, inode, "sysconf",
                                     reinterpret_cast<void*>(hooked_sysconf), nullptr);
                api->pltHookRegister(dev, inode, "sysinfo",
                                     reinterpret_cast<void*>(hooked_sysinfo), nullptr);
            }
            api->pltHookRegister(dev, inode, "open",
                                 reinterpret_cast<void*>(hooked_open), nullptr);
            api->pltHookRegister(dev, inode, "openat",
                                 reinterpret_cast<void*>(hooked_openat), nullptr);
            api->pltHookRegister(dev, inode, "__open_2",
                                 reinterpret_cast<void*>(hooked_open_2), nullptr);
            api->pltHookRegister(dev, inode, "__openat_2",
                                 reinterpret_cast<void*>(hooked_openat_2), nullptr);
            api->pltHookRegister(dev, inode, "fopen",
                                 reinterpret_cast<void*>(hooked_fopen), nullptr);
        }
        if (isDataApp && g_shield.chipsetActive) {
            api->pltHookRegister(dev, inode, "__system_property_get",
                                 reinterpret_cast<void*>(hooked_prop_get), nullptr);
            api->pltHookRegister(dev, inode, "__system_property_read",
                                 reinterpret_cast<void*>(hooked_prop_read), nullptr);
            api->pltHookRegister(dev, inode, "__system_property_read_callback",
                                 reinterpret_cast<void*>(hooked_prop_read_cb), nullptr);
        }
    }
    api->pltHookCommit();
}

void addPayloadProp(ShieldPayload& reply, const char* key, const std::string& origVal, const std::string& spoofVal) {
    if (reply.count >= kMaxPropEntries || !key || isSecuritySensitiveProp(key)) return;
    PropEntry& ent = reply.entries[reply.count++];
    safeCopy(ent.key, sizeof(ent.key), key);
    safeCopy(ent.orig, sizeof(ent.orig), origVal);
    safeCopy(ent.spoof, sizeof(ent.spoof), spoofVal);
}

void companionHandler(int clientFd) {
    uint32_t pkgLen = 0;
    ShieldPayload reply{};

    if (!readExact(clientFd, &pkgLen, sizeof(pkgLen)) || pkgLen == 0 || pkgLen >= sizeof(reply.pkg)) {
        writeExact(clientFd, &reply, sizeof(reply));
        return;
    }

    std::string procName(pkgLen, '\0');
    if (!readExact(clientFd, procName.data(), pkgLen)) {
        writeExact(clientFd, &reply, sizeof(reply));
        return;
    }

    std::string basePkg = procName;
    auto colon = basePkg.find(':');
    if (colon != std::string::npos) basePkg.resize(colon);

    pthread_mutex_lock(&g_companionLock);
    ShieldConfig cfg = loadShieldConfig();
    bool denylisted = isInUserDenylist(basePkg);

    const char* shieldScope = nullptr;
    if (!cfg.safeMode && cfg.spoofEnabled) {
        if (isTargetGooglePkg(basePkg) && cfg.piShieldEnabled) {
            shieldScope = "pi";
        } else if (isSettingsPkg(basePkg) && cfg.excludeSettings) {
            shieldScope = "settings";
        } else if (denylisted) {
            shieldScope = "denylist";
        }
    }

    if (shieldScope != nullptr) {
        auto orig = loadOrigMap();
        auto spoof = loadSpoofMap();
        if (!orig.empty() && !spoof.empty() && orig["ro.product.model"] != spoof["ro.product.model"]) {
            reply.mode = MODE_SHIELD_STOCK;
            reply.active = true;
            safeCopy(reply.scope, sizeof(reply.scope), shieldScope);
            safeCopy(reply.pkg, sizeof(reply.pkg), procName);

            for (const auto& kv : spoof) {
                auto it = orig.find(kv.first);
                std::string origVal = (it != orig.end()) ? it->second : "";
                if (origVal == kv.second) continue;
                addPayloadProp(reply, kv.first.c_str(), origVal, kv.second);
            }

            safeCopy(reply.buildOrigBrand, sizeof(reply.buildOrigBrand), orig["ro.product.brand"]);
            safeCopy(reply.buildSpoofBrand, sizeof(reply.buildSpoofBrand), spoof["ro.product.brand"]);
            safeCopy(reply.buildOrigMfg, sizeof(reply.buildOrigMfg), orig["ro.product.manufacturer"]);
            safeCopy(reply.buildSpoofMfg, sizeof(reply.buildSpoofMfg), spoof["ro.product.manufacturer"]);
            safeCopy(reply.buildOrigModel, sizeof(reply.buildOrigModel), orig["ro.product.model"]);
            safeCopy(reply.buildSpoofModel, sizeof(reply.buildSpoofModel), spoof["ro.product.model"]);
            safeCopy(reply.buildOrigDevice, sizeof(reply.buildOrigDevice), orig["ro.product.device"]);
            safeCopy(reply.buildSpoofDevice, sizeof(reply.buildSpoofDevice), spoof["ro.product.device"]);
            safeCopy(reply.buildOrigProduct, sizeof(reply.buildOrigProduct), orig["ro.product.name"]);
            safeCopy(reply.buildSpoofProduct, sizeof(reply.buildSpoofProduct), spoof["ro.product.name"]);
        }
    } else if (!cfg.safeMode && !denylisted && !isSystemCriticalPkg(basePkg) &&
               (cfg.chipsetEnabled || cfg.ramEnabled) && isTargetGamePkg(basePkg)) {
        auto gw = loadGameHwEnv();
        if (gw["GAME_HW_ACTIVE"] == "1") {
            std::string socModel = gw["SOC_MODEL"];
            std::string socMfg = gw["SOC_MANUFACTURER"];
            std::string boardPlat = gw["BOARD_PLATFORM"];
            std::string hw = gw["HARDWARE"];
            std::string cpuHw = gw["CPUINFO_HARDWARE"];
            std::string chipFam = gw["CHIPSET_FAMILY"];
            std::string chipPreset = gw["CHIPSET_PRESET"];
            unsigned long ramGbVal = std::strtoul(gw["RAM_GB"].c_str(), nullptr, 10);

            bool chOn = cfg.chipsetEnabled && (gw["CHIPSET_ENABLED"] == "1") && !socModel.empty();
            bool ramOn = cfg.ramEnabled && (gw["RAM_ENABLED"] == "1") && ramGbVal >= 4 && ramGbVal <= 64;

            if (chOn || ramOn) {
                reply.mode = MODE_GAME_HW;
                reply.active = true;
                reply.chipsetActive = chOn;
                reply.ramActive = ramOn;
                reply.ramGb = ramOn ? static_cast<uint32_t>(ramGbVal) : 0;
                safeCopy(reply.scope, sizeof(reply.scope), "game_hw");
                safeCopy(reply.pkg, sizeof(reply.pkg), procName);
                safeCopy(reply.chipsetPreset, sizeof(reply.chipsetPreset), chipPreset);
                safeCopy(reply.socModel, sizeof(reply.socModel), socModel);
                safeCopy(reply.socManufacturer, sizeof(reply.socManufacturer), socMfg);
                safeCopy(reply.boardPlatform, sizeof(reply.boardPlatform), boardPlat);
                safeCopy(reply.hardware, sizeof(reply.hardware), hw);
                safeCopy(reply.cpuinfoHardware, sizeof(reply.cpuinfoHardware), cpuHw);

                if (chOn) {
                    addPayloadProp(reply, "ro.soc.model", "", socModel);
                    addPayloadProp(reply, "ro.soc.manufacturer", "", socMfg);
                    addPayloadProp(reply, "ro.board.platform", "", boardPlat);
                    addPayloadProp(reply, "ro.product.board", "", boardPlat);
                    addPayloadProp(reply, "ro.hardware", "", hw);
                    addPayloadProp(reply, "ro.hardware.chipname", "", socModel);
                    addPayloadProp(reply, "ro.chipname", "", socModel);
                    addPayloadProp(reply, "ro.mediatek.platform", "",
                                   (chipFam == "dimensity") ? socModel : std::string(""));
                }
            }
        }
    }
    pthread_mutex_unlock(&g_companionLock);

    writeExact(clientFd, &reply, sizeof(reply));
}

class KgxPlayIntegrityShield : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api* api, JNIEnv* env) override {
        api_ = api;
        env_ = env;
    }

    void preServerSpecialize(zygisk::ServerSpecializeArgs* /*args*/) override {
        api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs* args) override {
        if (!args || !args->nice_name) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        const char* rawPkg = env_->GetStringUTFChars(args->nice_name, nullptr);
        if (!rawPkg) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        std::string procName(rawPkg);
        env_->ReleaseStringUTFChars(args->nice_name, rawPkg);

        int fd = api_->connectCompanion();
        if (fd < 0) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        uint32_t len = static_cast<uint32_t>(procName.size());
        ShieldPayload payload{};
        if (!writeExact(fd, &len, sizeof(len)) ||
            !writeExact(fd, procName.data(), len) ||
            !readExact(fd, &payload, sizeof(payload))) {
            payload.active = false;
        }
        close(fd);

        bool validShield = (payload.mode == MODE_SHIELD_STOCK && payload.count > 0);
        bool validGameHw = (payload.mode == MODE_GAME_HW && (payload.chipsetActive || payload.ramActive));
        if (!payload.active || (!validShield && !validGameHw)) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        payload_ = payload;
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs* /*args*/) override {
        if (!payload_.active) return;

        g_shield = payload_;
        snapshotOrigLibcFns();

        if (payload_.mode == MODE_SHIELD_STOCK) {
            jclass buildCls = env_->FindClass("android/os/Build");
            if (buildCls) {
                restoreBuildFieldIfSpoofed(env_, buildCls, "BRAND", payload_.buildSpoofBrand, payload_.buildOrigBrand);
                restoreBuildFieldIfSpoofed(env_, buildCls, "MANUFACTURER", payload_.buildSpoofMfg, payload_.buildOrigMfg);
                restoreBuildFieldIfSpoofed(env_, buildCls, "MODEL", payload_.buildSpoofModel, payload_.buildOrigModel);
                restoreBuildFieldIfSpoofed(env_, buildCls, "DEVICE", payload_.buildSpoofDevice, payload_.buildOrigDevice);
                restoreBuildFieldIfSpoofed(env_, buildCls, "PRODUCT", payload_.buildSpoofProduct, payload_.buildOrigProduct);
                env_->DeleteLocalRef(buildCls);
            } else if (env_->ExceptionCheck()) {
                env_->ExceptionClear();
            }

            registerPltHooksForShield(api_);
            int jniHooked = registerJniSysPropsHooks(api_, env_);
            LOGI("Shield active in %s (%u props, jni=%d, scope=%s): %s -> stock %s (%s)",
                 payload_.pkg, payload_.count, jniHooked,
                 payload_.scope[0] ? payload_.scope : "pi",
                 payload_.buildSpoofModel, payload_.buildOrigModel, payload_.buildOrigDevice);
            return;
        }

        if (payload_.mode == MODE_GAME_HW) {
            int jniHooked = 0;
            int procJniHooked = 0;

            if (payload_.chipsetActive) {
                jclass buildCls = env_->FindClass("android/os/Build");
                if (buildCls) {
                    setBuildStringField(env_, buildCls, "SOC_MODEL", payload_.socModel);
                    setBuildStringField(env_, buildCls, "SOC_MANUFACTURER", payload_.socManufacturer);
                    setBuildStringField(env_, buildCls, "BOARD", payload_.boardPlatform);
                    setBuildStringField(env_, buildCls, "HARDWARE", payload_.hardware);
                    env_->DeleteLocalRef(buildCls);
                } else if (env_->ExceptionCheck()) {
                    env_->ExceptionClear();
                }
                jniHooked = registerJniSysPropsHooks(api_, env_);
            }
            if (payload_.ramActive) {
                procJniHooked = registerJniProcessHooks(api_, env_);
            }

            registerPltHooksForGameHw(api_);
            LOGI("GameHW active in %s (chipset=%s[%s/%s], ram=%uGB, jni=%d, proc_jni=%d)",
                 payload_.pkg,
                 payload_.chipsetActive ? payload_.socModel : "off",
                 payload_.boardPlatform,
                 payload_.hardware,
                 payload_.ramActive ? payload_.ramGb : 0U,
                 jniHooked,
                 procJniHooked);
        }
    }

private:
    zygisk::Api* api_ = nullptr;
    JNIEnv* env_ = nullptr;
    ShieldPayload payload_{};
};

}  // namespace

REGISTER_ZYGISK_MODULE(KgxPlayIntegrityShield)
REGISTER_ZYGISK_COMPANION(companionHandler)
