#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# KSU Ultimate Gaming X - Whole-System Persistent Spoof Engine + Play Integrity Shield

SPOOF_SAFE_PROPS="
ro.product.brand
ro.product.manufacturer
ro.product.model
ro.product.device
ro.product.name
ro.build.product
ro.product.marketname
ro.vendor.oplus.market.name
ro.product.system.brand
ro.product.system.manufacturer
ro.product.system.model
ro.product.system.device
ro.product.system.name
ro.product.system.marketname
ro.product.product.brand
ro.product.product.manufacturer
ro.product.product.model
ro.product.product.device
ro.product.product.name
ro.product.product.marketname
"

SPOOF_LEGACY_INTEGRITY_PROPS="
ro.product.vendor.brand
ro.product.vendor.manufacturer
ro.product.vendor.model
ro.product.vendor.device
ro.product.vendor.name
ro.product.vendor.marketname
ro.product.odm.brand
ro.product.odm.manufacturer
ro.product.odm.model
ro.product.odm.device
ro.product.odm.name
ro.product.odm.marketname
ro.build.fingerprint
ro.system.build.fingerprint
ro.vendor.build.fingerprint
ro.odm.build.fingerprint
ro.product.build.fingerprint
"

spoof_resolve_prop_value() {
    local prop="$1" p_brand="$2" p_mfg="$3" p_model="$4" p_device="$5" p_product="$6" p_label="$7"
    case "$prop" in
        *.brand) printf '%s' "$p_brand" ;;
        *.manufacturer) printf '%s' "$p_mfg" ;;
        *.model) printf '%s' "$p_model" ;;
        *.device) printf '%s' "$p_device" ;;
        *.name|ro.build.product)
            case "$prop" in
                ro.vendor.oplus.market.name) printf '%s' "$p_label" ;;
                *) printf '%s' "$p_product" ;;
            esac
            ;;
        *.marketname) printf '%s' "$p_label" ;;
        *) printf '' ;;
    esac
}

# Run before installation stages system.prop and before post-fs-data applies it.
# Look at vendor and ODM even if an older release replaced ro.product.device.
spoof_prepare_device_guard() {
    local prop device identified=0 reason=""
    for prop in ro.product.vendor.device ro.product.odm.device ro.product.device; do
        device="$(getprop "$prop" 2>/dev/null)"
        case "$device" in
            raphael|raphaelin) reason="Redmi K20 Pro / Mi 9T Pro"; break ;;
            ''|unknown) ;;
            *) identified=1 ;;
        esac
    done
    if [ -z "$reason" ] && [ "$identified" = 0 ]; then
        reason="device identity unavailable"
    fi
    if [ -z "$reason" ] && [ -f "$KGX_MODDIR/.stock_identity_only" ]; then
        # Preserve a hardware match across soft reboots. Retry an unavailable ID.
        case "$(cat "$KGX_MODDIR/.stock_identity_only")" in
            "device identity unavailable") rm -f "$KGX_MODDIR/.stock_identity_only" || return 1 ;;
            *) reason="Redmi K20 Pro / Mi 9T Pro" ;;
        esac
    fi
    [ -n "$reason" ] || return 0

    printf '%s\n' "$reason" > "$KGX_MODDIR/.stock_identity_only" || return 1
    rm -f "$KGX_MODDIR/system.prop" "$KGX_DATA_DIR/state/active_spoof.env" \
        "$KGX_DATA_DIR/state/zygisk_rules.conf" || return 1
    kgx_set_config SPOOF_ENABLED 0 || return 1
    kgx_log "WARN" "compat" "Keeping stock Android device identity: $reason."
}

spoof_capture_original() {
    [ ! -f "$KGX_MODDIR/.stock_identity_only" ] || return 0
    local orig_file="$KGX_DATA_DIR/state/orig_props.tsv"
    local tmp="$orig_file.tmp.$$"
    local prop val cur_model orig_model

    mkdir -p "$KGX_DATA_DIR/state" 2>/dev/null || true

    if [ ! -f "$orig_file" ] || [ ! -s "$orig_file" ]; then
        : > "$tmp"
        for prop in $SPOOF_SAFE_PROPS $SPOOF_LEGACY_INTEGRITY_PROPS; do
            kgx_is_prop_allowed "$prop" || continue
            val="$(getprop "$prop" 2>/dev/null | tr -d '\r')"
            printf '%s\t%s\n' "$prop" "$val" >> "$tmp"
        done
        mv "$tmp" "$orig_file"
        kgx_log "INFO" "spoof" "Captured original stock device properties snapshot."
        return 0
    fi

    # Do not pollute orig_props.tsv if system props are already actively spoofed
    if [ -f "$KGX_DATA_DIR/state/active_spoof.env" ]; then
        return 0
    fi
    orig_model="$(awk -F '\t' '$1=="ro.product.model"{print $2; exit}' "$orig_file" 2>/dev/null | tr -d '\r')"
    cur_model="$(getprop ro.product.model 2>/dev/null | tr -d '\r')"
    if [ -n "$orig_model" ] && [ -n "$cur_model" ] && [ "$orig_model" != "$cur_model" ]; then
        return 0
    fi

    for prop in $SPOOF_SAFE_PROPS $SPOOF_LEGACY_INTEGRITY_PROPS; do
        kgx_is_prop_allowed "$prop" || continue
        if ! awk -F '\t' -v k="$prop" '$1==k{f=1} END{exit !f}' "$orig_file" 2>/dev/null; then
            val="$(getprop "$prop" 2>/dev/null | tr -d '\r')"
            printf '%s\t%s\n' "$prop" "$val" >> "$orig_file"
        fi
    done
    return 0
}

spoof_clear_system_prop() {
    if [ -f "$KGX_MODDIR/system.prop" ]; then
        rm -f "$KGX_MODDIR/system.prop" 2>/dev/null || true
        kgx_log "INFO" "spoof" "Removed persistent module system.prop."
    fi
}

spoof_cleanup_legacy_integrity_props() {
    local rp_bin="${1:-}"
    local orig_file="$KGX_DATA_DIR/state/orig_props.tsv"
    local prop orig_val cur_val reverted=0

    [ -n "$rp_bin" ] && [ -f "$orig_file" ] || return 0
    for prop in $SPOOF_LEGACY_INTEGRITY_PROPS; do
        orig_val="$(awk -F '\t' -v k="$prop" '$1==k{print $2; exit}' "$orig_file" 2>/dev/null | tr -d '\r')"
        cur_val="$(getprop "$prop" 2>/dev/null | tr -d '\r')"
        if [ -n "$orig_val" ]; then
            if [ "$cur_val" != "$orig_val" ]; then
                "$rp_bin" -n "$prop" "$orig_val" >/dev/null 2>&1 || true
                reverted=$((reverted + 1))
            fi
        else
            if [ -n "$cur_val" ]; then
                "$rp_bin" --delete "$prop" >/dev/null 2>&1 || true
                reverted=$((reverted + 1))
            fi
        fi
    done
    if [ "$reverted" -gt 0 ]; then
        kgx_log "INFO" "spoof" "Reverted $reverted legacy vendor/odm/fingerprint props to stock for Play Integrity safety."
    fi
    return 0
}

spoof_write_system_prop() {
    [ ! -f "$KGX_MODDIR/.stock_identity_only" ] || return 1
    local profile_id="$1"
    local drow _s p_label p_brand p_mfg p_model p_device p_product
    local sp_file="$KGX_MODDIR/system.prop"
    local tmp="$sp_file.tmp.$$"
    local prop val

    drow="$(matcher_get_device_row "$profile_id")" || {
        kgx_log "ERROR" "spoof" "Cannot write system.prop: unknown profile '$profile_id'"
        return 1
    }
    IFS='	' read -r _s p_label _s _s _s _s _s _s p_brand p_mfg p_model p_device p_product _s <<EOF
$drow
EOF

    {
        printf '# KSU Ultimate Gaming X v3.0 - Whole-System Safe Spoof (%s)\n' "$p_label"
        printf '# Play Integrity Safe: never writes fingerprint, vendor, or odm identity props globally.\n'
        for prop in $SPOOF_SAFE_PROPS; do
            kgx_is_spoof_write_allowed "$prop" || continue
            val="$(spoof_resolve_prop_value "$prop" "$p_brand" "$p_mfg" "$p_model" "$p_device" "$p_product" "$p_label")"
            if [ -n "$val" ] && kgx_sanitize_prop_val "$val"; then
                printf '%s=%s\n' "$prop" "$val"
            fi
        done
    } > "$tmp" && mv "$tmp" "$sp_file"
    chmod 0644 "$sp_file" 2>/dev/null || true
    kgx_log "INFO" "spoof" "Wrote safe whole-system system.prop for '$p_label' ($p_model)."
    return 0
}

spoof_set_prop_safe() {
    local rp_bin="$1"
    local prop="$2"
    local val="$3"

    if ! kgx_is_spoof_write_allowed "$prop"; then
        kgx_log "ERROR" "spoof" "SECURITY BLOCK: Attempted spoof of protected/non-safe property '$prop'"
        return 1
    fi
    if ! kgx_sanitize_prop_val "$val"; then
        kgx_log "WARN" "spoof" "Rejected invalid spoof value for '$prop'"
        return 1
    fi

    if [ "$(getprop "$prop" 2>/dev/null | tr -d '\r')" = "$val" ]; then
        return 0
    fi
    "$rp_bin" -n "$prop" "$val" >/dev/null 2>&1
}

spoof_apply_props_resetprop() {
    local rp_bin="$1" p_brand="$2" p_mfg="$3" p_model="$4" p_device="$5" p_product="$6" p_label="$7"
    local prop val

    [ -n "$rp_bin" ] || return 0
    for prop in $SPOOF_SAFE_PROPS; do
        val="$(spoof_resolve_prop_value "$prop" "$p_brand" "$p_mfg" "$p_model" "$p_device" "$p_product" "$p_label")"
        [ -n "$val" ] && spoof_set_prop_safe "$rp_bin" "$prop" "$val"
    done
}

spoof_write_active_state() {
    local profile_id="$1" p_label="$2" p_brand="$3" p_mfg="$4" p_model="$5" p_device="$6" p_product="$7"
    cat > "$KGX_DATA_DIR/state/active_spoof.env" <<EOF
SPOOF_ACTIVE=1
SPOOF_SCOPE='global_persistent'
SPOOF_PKG='*'
SPOOF_PROFILE_ID='$profile_id'
SPOOF_LABEL='$p_label'
SPOOF_BRAND='$p_brand'
SPOOF_MANUFACTURER='$p_mfg'
SPOOF_MODEL='$p_model'
SPOOF_DEVICE='$p_device'
SPOOF_PRODUCT='$p_product'
EOF
}

spoof_apply_global_persistent() {
    local profile_id="${1:-}"
    local rp_bin drow _s p_label p_brand p_mfg p_model p_device p_product

    kgx_load_config
    [ -n "$profile_id" ] || profile_id="${GLOBAL_SPOOF_PROFILE:-realme_14_5g}"

    if [ "${SAFE_MODE:-0}" = "1" ] || [ "${SPOOF_ENABLED:-1}" != "1" ]; then
        spoof_clear_system_prop
        return 0
    fi

    spoof_capture_original
    rm -f "$KGX_DATA_DIR/state/zygisk_rules.conf" 2>/dev/null || true

    drow="$(matcher_get_device_row "$profile_id")" || {
        kgx_log "ERROR" "spoof" "Unknown global spoof profile '$profile_id'"
        return 1
    }
    IFS='	' read -r _s p_label _s _s _s _s _s _s p_brand p_mfg p_model p_device p_product _s <<EOF
$drow
EOF

    rp_bin="$(kgx_find_resetprop 2>/dev/null || true)"
    if [ -n "$rp_bin" ]; then
        spoof_cleanup_legacy_integrity_props "$rp_bin"
        spoof_apply_props_resetprop "$rp_bin" "$p_brand" "$p_mfg" "$p_model" "$p_device" "$p_product" "$p_label"
    fi

    spoof_write_system_prop "$profile_id"
    spoof_write_active_state "$profile_id" "$p_label" "$p_brand" "$p_mfg" "$p_model" "$p_device" "$p_product"
    spoof_sync_game_hw_state
    kgx_log "INFO" "spoof" "Applied whole-system persistent spoof '$p_label' ($p_model) with Play Integrity Shield=${PLAY_INTEGRITY_SHIELD:-1}"
    return 0
}

spoof_profile_default_chipset() {
    local pid="${1:-}" soc="${2:-}"
    case "$pid" in
        galaxy_s26_ultra|redmagic_11_pro|xiaomi_17_ultra|oneplus_15|iqoo_15)
            printf 'sm8850\n' ;;
        rog_phone_9_pro|redmagic_10_pro|galaxy_s25_ultra|xiaomi_15_ultra|oneplus_13|iqoo_13|realme_gt7_pro|redmi_k80_pro)
            printf 'sm8750\n' ;;
        rog_phone_8_pro|redmagic_9_pro|xiaomi_14_pro|galaxy_s24_ultra|oneplus_12|iqoo_12)
            printf 'sm8650\n' ;;
        rog_phone_7_ult|redmagic_8s_pro|poco_f6_pro|galaxy_s23_ultra|xperia_1_v)
            printf 'sm8550\n' ;;
        rog_phone_6)
            printf 'sm8475\n' ;;
        blackshark_5_pro)
            printf 'sm8450\n' ;;
        realme_14_5g)
            printf 'sm6650\n' ;;
        redmi_k80_ultra|vivo_x200_pro)
            printf 'mt6991\n' ;;
        redmi_k70_ultra)
            printf 'mt6989\n' ;;
        xiaomi_13t_pro)
            printf 'mt6985\n' ;;
        poco_x6_pro)
            printf 'mt6897\n' ;;
        galaxy_s24_exynos)
            printf 's5e9945\n' ;;
        pixel_8_pro)
            printf 'tensor_g3\n' ;;
        iphone_17*)
            printf 'apple_a19_pro\n' ;;
        iphone_16*|ipad_pro_m4*)
            printf 'apple_a18_pro\n' ;;
        iphone_15_pro*|ipad_pro_m2*)
            printf 'apple_a17_pro\n' ;;
        iphone_15*|iphone_14_pro*)
            printf 'apple_a16\n' ;;
        iphone_*|ipad_*)
            printf 'apple_a15\n' ;;
        *)
            case "$soc" in
                dimensity) printf 'mt6991\n' ;;
                exynos) printf 's5e9945\n' ;;
                tensor) printf 'tensor_g3\n' ;;
                apple) printf 'apple_a15\n' ;;
                *) printf 'sm8750\n' ;;
            esac
            ;;
    esac
}

spoof_get_chipset_row() {
    local cid="$1" row=""
    [ -f "$KGX_MODDIR/data/chipsets.tsv" ] || return 1
    row="$(awk -F '\t' -v id="$cid" '!/^#/ && NF>=9 && $1==id {print; exit}' "$KGX_MODDIR/data/chipsets.tsv")"
    [ -n "$row" ] || return 1
    printf '%s\n' "$row"
    return 0
}

spoof_sync_game_hw_state() {
    local state_file="$KGX_DATA_DIR/state/game_hw_spoof.env"
    local tmp="$state_file.tmp.$$"
    local cid="" crow="" pid drow _s p_soc="" p_ram="16"
    local ch_en ram_en c_id c_lbl c_fam c_soc_m c_soc_mfg c_board c_hw c_cpu_hw target_ram

    kgx_load_config
    ch_en="${SPOOF_CHIPSET_ENABLED:-1}"
    ram_en="${SPOOF_RAM_ENABLED:-1}"

    if [ "${SAFE_MODE:-0}" = "1" ] || { [ "$ch_en" != "1" ] && [ "$ram_en" != "1" ]; }; then
        rm -f "$state_file" 2>/dev/null || true
        return 0
    fi

    pid="${GLOBAL_SPOOF_PROFILE:-realme_14_5g}"
    drow="$(matcher_get_device_row "$pid" 2>/dev/null || true)"
    if [ -n "$drow" ]; then
        IFS='	' read -r _s _s _s p_soc _s _s _s p_ram _s <<EOF
$drow
EOF
    fi

    cid="${SPOOF_CHIPSET_PRESET:-auto}"
    if [ -z "$cid" ] || [ "$cid" = "auto" ]; then
        cid="$(spoof_profile_default_chipset "$pid" "$p_soc")"
    fi
    crow="$(spoof_get_chipset_row "$cid" 2>/dev/null || true)"
    if [ -z "$crow" ]; then
        cid="sm8750"
        crow="$(spoof_get_chipset_row "$cid" 2>/dev/null || true)"
    fi
    if [ -n "$crow" ]; then
        IFS='	' read -r c_id c_lbl c_fam _s c_soc_m c_soc_mfg c_board c_hw c_cpu_hw <<EOF
$crow
EOF
    else
        c_id="sm8750"
        c_lbl="Snapdragon 8 Elite"
        c_fam="snapdragon"
        c_soc_m="SM8750"
        c_soc_mfg="QTI"
        c_board="sun"
        c_hw="qcom"
        c_cpu_hw="Qualcomm Technologies, Inc SM8750"
    fi

    target_ram="${SPOOF_RAM_GB:-auto}"
    if [ -z "$target_ram" ] || [ "$target_ram" = "auto" ]; then
        target_ram="${p_ram:-16}"
    fi
    kgx_sanitize_int "$target_ram" || target_ram=16
    [ "$target_ram" -ge 2 ] && [ "$target_ram" -le 64 ] || target_ram=16

    mkdir -p "$KGX_DATA_DIR/state" 2>/dev/null || true
    cat > "$tmp" <<EOF
GAME_HW_ACTIVE=1
CHIPSET_ENABLED=$ch_en
CHIPSET_PRESET='$c_id'
CHIPSET_LABEL='$c_lbl'
CHIPSET_FAMILY='$c_fam'
SOC_MODEL='$c_soc_m'
SOC_MANUFACTURER='$c_soc_mfg'
BOARD_PLATFORM='$c_board'
HARDWARE='$c_hw'
CPUINFO_HARDWARE='$c_cpu_hw'
RAM_ENABLED=$ram_en
RAM_GB=$target_ram
EOF
    mv "$tmp" "$state_file" && chmod 0644 "$state_file" 2>/dev/null || true
    return 0
}

spoof_list_chipsets_json() {
    local src="$KGX_MODDIR/data/chipsets.tsv"
    local first=1 c_id c_lbl c_fam c_gpu c_soc_m c_soc_mfg c_board c_hw c_cpu_hw
    printf '{"ok":true,"chipsets":['
    if [ -f "$src" ]; then
        while IFS='	' read -r c_id c_lbl c_fam c_gpu c_soc_m c_soc_mfg c_board c_hw c_cpu_hw || [ -n "$c_id" ]; do
            case "$c_id" in ''|\#*) continue ;; esac
            [ "$first" -eq 0 ] && printf ','
            first=0
            printf '{"id":"%s","label":"%s","soc_family":"%s","gpu_family":"%s","soc_model":"%s","soc_manufacturer":"%s","board_platform":"%s","hardware":"%s","cpuinfo_hardware":"%s"}' \
                "$(json_escape "$c_id")" "$(json_escape "$c_lbl")" "$(json_escape "$c_fam")" "$(json_escape "$c_gpu")" \
                "$(json_escape "$c_soc_m")" "$(json_escape "$c_soc_mfg")" "$(json_escape "$c_board")" \
                "$(json_escape "$c_hw")" "$(json_escape "$c_cpu_hw")"
        done < "$src"
    fi
    printf ']}\n'
}

spoof_import_device_list() {
    local src_path="${1:-}"
    local mode="${2:-merge}"
    local dst="$KGX_DATA_DIR/profiles/device_catalog.tsv"
    local tmp="$dst.tmp.$$"
    local stats imp=0 skp=0 tot=0

    case "$mode" in
        merge|replace) ;;
        *)
            printf '{"ok":false,"error":"Usage: import <path> [merge|replace]"}\n'
            return 1
            ;;
    esac

    case "$src_path" in
        ''|*..*|*';'*|*'`'*|*'$'*|*'<'*|*'>'*|*'|'*|*'&'*|*'\'*|*"$KGX_CR"*|*"$KGX_NL"*)
            printf '{"ok":false,"error":"Invalid import file path"}\n'
            return 1
            ;;
    esac

    case "$src_path" in
        /sdcard/*|/storage/emulated/0/*|/data/adb/ksu_gaming_x/*|/data/local/tmp/*|"$KGX_DATA_DIR"/*) ;;
        *)
            printf '{"ok":false,"error":"Import path must be under /sdcard/, /storage/emulated/0/, /data/local/tmp/, or module data dir"}\n'
            return 1
            ;;
    esac

    if [ ! -f "$src_path" ] || [ ! -r "$src_path" ]; then
        printf '{"ok":false,"error":"Import file not found or unreadable"}\n'
        return 1
    fi

    mkdir -p "$KGX_DATA_DIR/profiles" 2>/dev/null || true

    stats="$({
        if [ "$mode" = "merge" ] && [ -f "$dst" ]; then
            cat "$dst" 2>/dev/null || true
        fi
        printf '===KGX_SPLIT===\n'
        cat "$src_path" 2>/dev/null || true
    } | awk -v out_file="$tmp" '
    BEGIN {
        phase = 0
        ord_cnt = 0
        imported = 0
        skipped = 0
        hdr = "# id\tlabel\tcategory\tsoc_family\tgpu_family\ttier\tmax_hz\tram_gb\tbrand\tmanufacturer\tmodel\tdevice\tproduct\tfingerprint\tnotes"
    }
    {
        line = $0
        gsub(/\r/, "", line)
        if (line == "===KGX_SPLIT===") {
            phase = 1
            next
        }
        tline = line
        gsub(/^[ \t]+|[ \t]+$/, "", tline)
        if (tline == "" || substr(tline, 1, 1) == "#") next

        n = 0
        for (k = 1; k <= 15; k++) f[k] = ""

        if (index(line, "\t") > 0) {
            n = split(line, rawf, "\t")
            if (n < 13) {
                if (phase == 1) skipped++
                next
            }
            for (k = 1; k <= 15; k++) {
                v = (k <= n) ? rawf[k] : ""
                gsub(/^[ \t]+|[ \t]+$/, "", v)
                f[k] = v
            }
            if (f[14] == "") f[14] = "-"
            if (f[15] == "") f[15] = "Imported profile"
        } else if (phase == 1 && index(line, "|") > 0) {
            n = split(line, rawf, "|")
            if (n < 5) {
                skipped++
                next
            }
            for (k = 1; k <= n; k++) {
                gsub(/^[ \t]+|[ \t]+$/, "", rawf[k])
            }
            f[1] = rawf[1]
            f[2] = rawf[2]
            f[9] = rawf[3]
            f[10] = rawf[3]
            f[11] = rawf[4]
            f[12] = rawf[5]
            f[13] = (n >= 6 && rawf[6] != "") ? rawf[6] : rawf[5]

            bl = tolower(f[9])
            def_soc = (bl == "apple" || bl == "iphone") ? "apple" : "snapdragon"
            def_gpu = (bl == "apple" || bl == "iphone") ? "apple" : "adreno"
            def_cat = (bl == "apple" || bl == "iphone") ? "iphone" : (bl == "samsung" ? "samsung_ultra" : "other_gaming")

            f[4] = (n >= 7 && rawf[7] != "") ? tolower(rawf[7]) : def_soc
            f[5] = (n >= 8 && rawf[8] != "") ? tolower(rawf[8]) : def_gpu
            f[7] = (n >= 9 && rawf[9] != "") ? rawf[9] : "120"
            f[8] = (n >= 10 && rawf[10] != "") ? rawf[10] : "12"
            f[3] = (n >= 11 && rawf[11] != "") ? rawf[11] : def_cat
            f[6] = "3"
            f[14] = "-"
            f[15] = "Imported via file list"
        } else {
            if (phase == 1) skipped++
            next
        }

        id = f[1]
        if (id !~ /^[A-Za-z0-9_.-]+$/ || index(id, "..") > 0) {
            if (phase == 1) skipped++
            next
        }

        bad = 0
        for (k = 1; k <= 14; k++) {
            if (f[k] ~ /[;`$<>|&\t'\'']/) {
                bad = 1
                break
            }
        }
        gsub(/[\t\r\n]/, " ", f[15])
        if (bad || f[2] == "" || f[9] == "" || f[10] == "" || f[11] == "" || f[12] == "" || f[13] == "") {
            if (phase == 1) skipped++
            next
        }

        if (f[3] == "") f[3] = "other_gaming"
        if (f[4] == "") f[4] = "snapdragon"
        if (f[5] == "") f[5] = "adreno"

        t_val = (f[6] ~ /^[0-9]+$/) ? (f[6] + 0) : 2
        if (t_val < 1) t_val = 1
        if (t_val > 3) t_val = 3
        f[6] = t_val

        hz_val = (f[7] ~ /^[0-9]+$/) ? (f[7] + 0) : 120
        if (hz_val < 60) hz_val = 60
        if (hz_val > 240) hz_val = 240
        f[7] = hz_val

        ram_val = (f[8] ~ /^[0-9]+$/) ? (f[8] + 0) : 12
        if (ram_val < 2) ram_val = 2
        if (ram_val > 64) ram_val = 64
        f[8] = ram_val

        row = f[1]
        for (k = 2; k <= 15; k++) {
            row = row "\t" f[k]
        }

        if (!(id in rows)) {
            ord[++ord_cnt] = id
        }
        rows[id] = row
        if (phase == 1) imported++
    }
    END {
        if (imported > 0) {
            print hdr > out_file
            for (i = 1; i <= ord_cnt; i++) {
                id = ord[i]
                print rows[id] > out_file
            }
            close(out_file)
        }
        printf "%d\t%d\t%d\n", imported, skipped, ord_cnt
    }')" || {
        rm -f "$tmp" 2>/dev/null || true
        printf '{"ok":false,"error":"Failed parsing import file"}\n'
        return 1
    }

    IFS='	' read -r imp skp tot <<EOF
$stats
EOF
    [ "${imp:-0}" -gt 0 ] && [ -f "$tmp" ] || {
        rm -f "$tmp" 2>/dev/null || true
        printf '{"ok":false,"error":"No valid device rows found in file"}\n'
        return 1
    }

    mv "$tmp" "$dst" && chmod 0644 "$dst" 2>/dev/null || {
        rm -f "$tmp" 2>/dev/null || true
        printf '{"ok":false,"error":"Failed saving device_catalog.tsv"}\n'
        return 1
    }

    kgx_log "INFO" "spoof" "Imported $imp device rows ($mode) from $src_path (skipped=$skp, catalog=$tot)."
    printf '{"ok":true,"mode":"%s","imported":%s,"skipped":%s,"total_catalog":%s,"path":"%s"}\n' \
        "$mode" "$imp" "$skp" "$tot" "$(json_escape "$src_path")"
    return 0
}

spoof_catalog_status_json() {
    local cust=0 cat_c=0 builtin_c=0 ext_c=0 cat_exists="false" ext_exists="false"
    [ -f "$KGX_DATA_DIR/profiles/custom_profiles.tsv" ] && cust="$(awk '!/^[ \t]*#/ && NF>=14{c++} END{print c+0}' "$KGX_DATA_DIR/profiles/custom_profiles.tsv" 2>/dev/null)"
    if [ -f "$KGX_DATA_DIR/profiles/device_catalog.tsv" ]; then
        cat_exists="true"
        cat_c="$(awk '!/^[ \t]*#/ && NF>=14{c++} END{print c+0}' "$KGX_DATA_DIR/profiles/device_catalog.tsv" 2>/dev/null)"
    fi
    [ -f "$KGX_MODDIR/data/devices.tsv" ] && builtin_c="$(awk '!/^[ \t]*#/ && NF>=14{c++} END{print c+0}' "$KGX_MODDIR/data/devices.tsv" 2>/dev/null)"
    if [ -f "$KGX_MODDIR/data/devices_extended.tsv" ]; then
        ext_exists="true"
        ext_c="$(awk '!/^[ \t]*#/ && NF>=14{c++} END{print c+0}' "$KGX_MODDIR/data/devices_extended.tsv" 2>/dev/null)"
    fi
    printf '{"ok":true,"catalog_exists":%s,"extended_exists":%s,"custom_count":%s,"catalog_count":%s,"builtin_count":%s,"extended_count":%s}\n' \
        "$cat_exists" "$ext_exists" "${cust:-0}" "${cat_c:-0}" "${builtin_c:-0}" "${ext_c:-0}"
}

spoof_clear_catalog() {
    rm -f "$KGX_DATA_DIR/profiles/device_catalog.tsv" 2>/dev/null || true
    kgx_log "INFO" "spoof" "Cleared imported external device_catalog.tsv."
    printf '{"ok":true,"cleared":true}\n'
    return 0
}

spoof_apply() {
    local _pkg="${1:-}"
    local target_prof SPOOF_PROFILE_ID=""
    kgx_load_config
    if [ "${SAFE_MODE:-0}" = "1" ] || [ "${SPOOF_ENABLED:-1}" != "1" ]; then
        return 0
    fi
    target_prof="${GLOBAL_SPOOF_PROFILE:-realme_14_5g}"
    if [ -f "$KGX_DATA_DIR/state/active_spoof.env" ] && [ -f "$KGX_MODDIR/system.prop" ]; then
        . "$KGX_DATA_DIR/state/active_spoof.env"
        if [ "${SPOOF_PROFILE_ID:-}" = "$target_prof" ]; then
            return 0
        fi
    fi
    spoof_apply_global_persistent "$target_prof"
}

spoof_restore() {
    local preserve_global="${1:-0}"
    local orig_file="$KGX_DATA_DIR/state/orig_props.tsv"
    local active_file="$KGX_DATA_DIR/state/active_spoof.env"
    local rp_bin prop orig_val cur_val restored=0

    # Never replay a snapshot from a different ROM or a previously spoofed boot.
    # After a full reboot Android loads the ROM's own values.
    if [ -f "$KGX_MODDIR/.stock_identity_only" ]; then
        if [ "$preserve_global" = "1" ] && [ "${SAFE_MODE:-0}" != "1" ]; then
            rm -f "$KGX_MODDIR/system.prop" "$active_file" "$KGX_DATA_DIR/state/zygisk_rules.conf"
        else
            rm -f "$KGX_MODDIR/system.prop" "$active_file" "$KGX_DATA_DIR/state/zygisk_rules.conf" "$KGX_DATA_DIR/state/game_hw_spoof.env"
        fi
        return $?
    fi

    kgx_load_config
    if [ "$preserve_global" = "1" ] && [ "${SAFE_MODE:-0}" != "1" ] && [ "${SPOOF_ENABLED:-1}" = "1" ]; then
        kgx_log "INFO" "spoof" "Preserved active whole-system spoof on session exit."
        return 0
    fi

    spoof_clear_system_prop

    rp_bin="$(kgx_find_resetprop 2>/dev/null || true)"
    if [ -n "$rp_bin" ] && [ -f "$orig_file" ]; then
        while IFS='	' read -r prop orig_val || [ -n "$prop" ]; do
            [ -n "$prop" ] || continue
            kgx_is_prop_allowed "$prop" || continue
            cur_val="$(getprop "$prop" 2>/dev/null | tr -d '\r')"
            if [ -n "$orig_val" ]; then
                if [ "$cur_val" != "$orig_val" ]; then
                    "$rp_bin" -n "$prop" "$orig_val" >/dev/null 2>&1 || true
                    restored=$((restored + 1))
                fi
            else
                if [ -n "$cur_val" ]; then
                    "$rp_bin" --delete "$prop" >/dev/null 2>&1 || true
                    restored=$((restored + 1))
                fi
            fi
        done < "$orig_file"
    fi

    rm -f "$active_file" "$KGX_DATA_DIR/state/zygisk_rules.conf" "$KGX_DATA_DIR/state/game_hw_spoof.env" 2>/dev/null || true
    kgx_log "INFO" "spoof" "Restored stock device properties ($restored properties reverted)."
    return 0
}

spoof_create_custom_profile() {
    local id="$1" label="$2" soc="$3" gpu="$4" tier="$5" max_hz="$6" ram_gb="$7"
    local brand="$8" mfg="$9" model="${10}" device="${11}" product="${12}" fp="${13}" notes="${14:-Custom user profile}"
    local prof_file="$KGX_DATA_DIR/profiles/custom_profiles.tsv"
    local tmp="$prof_file.tmp.$$"

    kgx_sanitize_id "$id" || return 1
    kgx_sanitize_prop_val "$label" || return 1
    kgx_sanitize_int "$tier" || return 1
    kgx_sanitize_int "$max_hz" || return 1
    kgx_sanitize_int "$ram_gb" || return 1
    kgx_sanitize_prop_val "$brand" || return 1
    kgx_sanitize_prop_val "$mfg" || return 1
    kgx_sanitize_prop_val "$model" || return 1
    kgx_sanitize_prop_val "$device" || return 1
    kgx_sanitize_prop_val "$product" || return 1
    if [ -n "$fp" ]; then
        kgx_sanitize_prop_val "$fp" || return 1
    fi

    mkdir -p "$KGX_DATA_DIR/profiles" 2>/dev/null || true
    [ -f "$prof_file" ] || printf '# id\tlabel\tcategory\tsoc_family\tgpu_family\ttier\tmax_hz\tram_gb\tbrand\tmanufacturer\tmodel\tdevice\tproduct\tfingerprint\tnotes\n' > "$prof_file"

    local out_fp="$fp"
    [ -n "$out_fp" ] || out_fp="-"
    awk -F '\t' -v pid="$id" '$1!=pid' "$prof_file" > "$tmp"
    printf '%s\t%s\tcustom\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$id" "$label" "$soc" "$gpu" "$tier" "$max_hz" "$ram_gb" \
        "$brand" "$mfg" "$model" "$device" "$product" "$out_fp" "$notes" >> "$tmp"
    mv "$tmp" "$prof_file"
    kgx_log "INFO" "spoof" "Saved custom device profile '$id' ($model)."
    return 0
}

spoof_delete_custom_profile() {
    local id="$1"
    local prof_file="$KGX_DATA_DIR/profiles/custom_profiles.tsv"
    local tmp="$prof_file.tmp.$$"
    kgx_sanitize_id "$id" || return 1
    [ -f "$prof_file" ] || return 0
    awk -F '\t' -v pid="$id" '$1!=pid' "$prof_file" > "$tmp" && mv "$tmp" "$prof_file"
    kgx_log "INFO" "spoof" "Deleted custom device profile '$id'."
}

spoof_is_critical_no_stop() {
    case "$1" in
        android|com.android.systemui|com.kgx.ultimate|*launcher*|*inputmethod*|\
        me.weishu.kernelsu*|com.rifsxd.ksunext*|me.bmax.apatch*|com.topjohnwu.magisk*)
            return 0
            ;;
        *) return 1 ;;
    esac
}

spoof_denylist_count() {
    local dlist="$KGX_DATA_DIR/config/spoof_denylist.list"
    [ -f "$dlist" ] || { printf '0\n'; return 0; }
    awk '!/^[ \t]*#/ && NF>0{c++} END{print c+0}' "$dlist" 2>/dev/null
}

spoof_denylist_status_json() {
    local dlist="$KGX_DATA_DIR/config/spoof_denylist.list"
    local ex_set="false" cnt=0 pkgs_json="" line first=1
    kgx_load_config
    [ "${SPOOF_EXCLUDE_SETTINGS:-1}" = "1" ] && ex_set="true"

    if [ -f "$dlist" ]; then
        while IFS= read -r line || [ -n "$line" ]; do
            line="$(printf '%s' "$line" | tr -d '\r' | awk '{$1=$1;print}')"
            case "$line" in ''|\#*) continue ;; esac
            kgx_sanitize_pkg "$line" || continue
            [ "$first" -eq 0 ] && pkgs_json="${pkgs_json},"
            first=0
            pkgs_json="${pkgs_json}\"$(json_escape "$line")\""
            cnt=$((cnt + 1))
        done < "$dlist"
    fi

    printf '{"ok":true,"exclude_settings":%s,"builtin_settings":["com.android.settings","com.android.settings.intelligence","com.samsung.android.app.settings.bixby"],"count":%s,"packages":[%s]}\n' \
        "$ex_set" "$cnt" "$pkgs_json"
}

spoof_denylist_stop_changed() {
    local old_file="$1" new_file="$2" pkg
    command -v am >/dev/null 2>&1 || return 0
    if [ -f "$old_file" ]; then
        while IFS= read -r pkg || [ -n "$pkg" ]; do
            case "$pkg" in ''|\#*) continue ;; esac
            if ! grep -qx "$pkg" "$new_file" 2>/dev/null; then
                spoof_is_critical_no_stop "$pkg" || am force-stop "$pkg" >/dev/null 2>&1 || true
            fi
        done < "$old_file"
    fi
    if [ -f "$new_file" ]; then
        while IFS= read -r pkg || [ -n "$pkg" ]; do
            case "$pkg" in ''|\#*) continue ;; esac
            if [ ! -f "$old_file" ] || ! grep -qx "$pkg" "$old_file" 2>/dev/null; then
                spoof_is_critical_no_stop "$pkg" || am force-stop "$pkg" >/dev/null 2>&1 || true
            fi
        done < "$new_file"
    fi
    return 0
}

spoof_denylist_set_b64() {
    local b64="${1:-}"
    local dlist="$KGX_DATA_DIR/config/spoof_denylist.list"
    local tmp="$dlist.tmp.$$"
    local dec_file="$dlist.dec.$$"
    local decoded=""

    mkdir -p "$KGX_DATA_DIR/config" 2>/dev/null || true
    if [ -n "$b64" ]; then
        decoded="$(printf '%s' "$b64" | tr -d '\r\n' | base64 -d 2>/dev/null)" || return 1
    fi

    printf '# One package per line\n' > "$tmp"
    printf '%s\n' "$decoded" > "$dec_file"
    awk '
        {
            gsub(/\r/, "")
            gsub(/^[ \t]+|[ \t]+$/, "")
            if ($0 == "" || substr($0, 1, 1) == "#") next
            if ($0 ~ /^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z0-9_]+)+$/ && !seen[$0]++) {
                print $0
            }
        }' "$dec_file" >> "$tmp" 2>/dev/null
    rm -f "$dec_file" 2>/dev/null || true

    spoof_denylist_stop_changed "$dlist" "$tmp"
    mv "$tmp" "$dlist"
    chmod 0644 "$dlist" 2>/dev/null || true
    kgx_log "INFO" "spoof" "Updated Spoof Denylist ($(spoof_denylist_count) app(s))."
    return 0
}

spoof_denylist_add() {
    local pkg="$1"
    local dlist="$KGX_DATA_DIR/config/spoof_denylist.list"
    local tmp="$dlist.tmp.$$"
    kgx_sanitize_pkg "$pkg" || return 1
    mkdir -p "$KGX_DATA_DIR/config" 2>/dev/null || true
    [ -f "$dlist" ] || printf '# One package per line\n' > "$dlist"
    awk -v p="$pkg" '!/^[ \t]*$/ { gsub(/\r/,""); if ($0 == p) seen=1; print } END { if (!seen) print p }' "$dlist" > "$tmp"
    mv "$tmp" "$dlist"
    chmod 0644 "$dlist" 2>/dev/null || true
    if ! spoof_is_critical_no_stop "$pkg" && command -v am >/dev/null 2>&1; then
        am force-stop "$pkg" >/dev/null 2>&1 || true
    fi
    kgx_log "INFO" "spoof" "Added '$pkg' to Spoof Denylist."
    return 0
}

spoof_denylist_remove() {
    local pkg="$1"
    local dlist="$KGX_DATA_DIR/config/spoof_denylist.list"
    local tmp="$dlist.tmp.$$"
    kgx_sanitize_pkg "$pkg" || return 1
    [ -f "$dlist" ] || return 0
    awk -v p="$pkg" '{ gsub(/\r/,""); if ($0 != p) print }' "$dlist" > "$tmp"
    mv "$tmp" "$dlist"
    chmod 0644 "$dlist" 2>/dev/null || true
    if ! spoof_is_critical_no_stop "$pkg" && command -v am >/dev/null 2>&1; then
        am force-stop "$pkg" >/dev/null 2>&1 || true
    fi
    kgx_log "INFO" "spoof" "Removed '$pkg' from Spoof Denylist."
    return 0
}

spoof_list_installed_apps_json() {
    {
        printf '===USER===\n'
        if command -v pm >/dev/null 2>&1; then
            pm list packages -3 2>/dev/null | sed 's/^package://; s/[ \t].*//' | tr -d '\r' | sort -u
        fi
        printf '===SYS===\n'
        if command -v pm >/dev/null 2>&1; then
            pm list packages -s 2>/dev/null | sed 's/^package://; s/[ \t].*//' | tr -d '\r' | sort -u
        fi
    } | awk '
    function jesc(s) {
        gsub(/\\/, "\\\\", s)
        gsub(/"/, "\\\"", s)
        return s
    }
    BEGIN { sec = ""; u_out = ""; s_out = ""; nu = 0; ns = 0 }
    {
        gsub(/\r/, "")
        if ($0 == "===USER===") { sec = "USER"; next }
        if ($0 == "===SYS===")  { sec = "SYS";  next }
        if ($0 == "" || $0 == "com.kgx.ultimate") next
        if ($0 !~ /^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z0-9_]+)+$/) next
        if (sec == "USER") {
            if (!seen_u[$0]++) {
                u_out = u_out (nu ? "," : "") "\"" jesc($0) "\""
                nu++
            }
        } else if (sec == "SYS") {
            if (!seen_u[$0] && !seen_s[$0]++) {
                s_out = s_out (ns ? "," : "") "\"" jesc($0) "\""
                ns++
            }
        }
    }
    END {
        printf "{\"ok\":true,\"user_packages\":[%s],\"system_packages\":[%s]}\n", u_out, s_out
    }'
}

spoof_refresh_gms() {
    local stopped=0 pkg
    if command -v am >/dev/null 2>&1; then
        for pkg in com.android.vending com.google.android.gms; do
            am force-stop "$pkg" >/dev/null 2>&1 && stopped=$((stopped + 1)) || true
        done
    fi
    for croot in /data/data /data/user/0; do
        if [ -d "$croot/com.android.vending" ]; then
            rm -rf "$croot/com.android.vending/cache/"* "$croot/com.android.vending/code_cache/"* 2>/dev/null || true
        fi
    done
    kgx_log "INFO" "spoof" "Refreshed Play Store & GMS processes ($stopped stopped) for Play Integrity Shield reload."
    return 0
}

spoof_check_conflicts() {
    local mod_dir mid mname conflict_list="" conflict_count=0
    local rp_bin="" has_rp="false" has_zygisk="false" zygisk_daemon_ok="false" pi_shield="false" orig_captured="false"
    local shield_note

    kgx_load_config
    hw_load
    rp_bin="$(kgx_find_resetprop 2>/dev/null || true)"
    [ -n "$rp_bin" ] && has_rp="true"
    if kgx_is_zygisk_active; then
        has_zygisk="true"
        if [ -S /data/adb/rezygisk/zygiskd.sock ] || pidof zygiskd64 >/dev/null 2>&1 || pidof rezygiskd >/dev/null 2>&1; then
            zygisk_daemon_ok="true"
        fi
    fi
    [ -s "$KGX_DATA_DIR/state/orig_props.tsv" ] && orig_captured="true"
    if [ "${PLAY_INTEGRITY_SHIELD:-1}" = "1" ] && [ "$has_zygisk" = "true" ]; then
        pi_shield="true"
    fi

    if [ -d "$KGX_MODULES_ROOT" ]; then
        for mod_dir in "$KGX_MODULES_ROOT"/*; do
            [ -d "$mod_dir" ] || continue
            mid="${mod_dir##*/}"
            [ "$mid" = "ksu_ultimate_gaming_x" ] && continue
            [ -e "$mod_dir/disable" ] && continue
            [ -e "$mod_dir/remove" ] && continue

            case "$(printf '%s' "$mid" | tr '[:upper:]' '[:lower:]')" in
                *props*|*spoof*|*ih8sn*|*pixelify*|*unlocker*|*fps*)
                    mname="$mid"
                    if [ -f "$mod_dir/module.prop" ]; then
                        mname="$(awk -F '=' '/^name=/{print $2; exit}' "$mod_dir/module.prop" | tr -d '\r')"
                        [ -n "$mname" ] || mname="$mid"
                    fi
                    conflict_count=$((conflict_count + 1))
                    if [ -n "$conflict_list" ]; then
                        conflict_list="${conflict_list},"
                    fi
                    conflict_list="${conflict_list}{\"id\":\"$(json_escape "$mid")\",\"name\":\"$(json_escape "$mname")\",\"risk\":\"May overwrite ro.product.* props concurrently\"}"
                    ;;
            esac
        done
    fi

    if [ "$pi_shield" = "true" ] && [ "$zygisk_daemon_ok" = "true" ]; then
        shield_note="Stock-Identity Shield (Zygisk arm64-v8a.so) active & injected: GMS/Play Store, Settings & Denylist apps receive stock device identity while games see spoofed flagship."
    elif [ "$pi_shield" = "true" ]; then
        shield_note="Zygisk module enabled, waiting for Zygisk daemon socket (soft-reboot to initialize ReZygisk cleanly)."
    elif [ "${PLAY_INTEGRITY_SHIELD:-1}" = "1" ]; then
        shield_note="ReZygisk/ZygiskNext disabled or missing! Enable ReZygisk and Soft-Reboot so GMS/Play Store isolate back to stock model."
    else
        shield_note="Play Integrity Shield disabled in settings; GMS sees whole-system safe props."
    fi

    printf '{'
    printf '"has_resetprop":%s,' "$has_rp"
    printf '"resetprop_bin":"%s",' "$(json_escape "$rp_bin")"
    printf '"has_zygisk":%s,' "$has_zygisk"
    printf '"zygisk_active":%s,' "$zygisk_daemon_ok"
    printf '"play_integrity_shield":%s,' "$pi_shield"
    printf '"orig_captured":%s,' "$orig_captured"
    printf '"gpu_vendor":"%s",' "$(json_escape "$GPU_VENDOR")"
    printf '"conflict_count":%s,' "$conflict_count"
    printf '"conflicts":[%s],' "$conflict_list"
    printf '"shield_note":"%s"' "$(json_escape "$shield_note")"
    printf '}\n'
}
