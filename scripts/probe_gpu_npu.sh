#!/usr/bin/env sh
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# OpenMonitor GPU/NPU capability probe (SPEC.md section 7; core/gpu_npu.cpp).
#
# Dumps readability + content samples of every sysfs node the GPU/NPU
# foundation collectors scan:
#   * the devfreq class (/sys/class/devfreq) — every device directory and the
#     nodes the collector reads per device (cur_freq, min_freq, max_freq,
#     available_frequencies, cur_load, trans_stat, governor; `state` too when
#     the kernel exposes it, informational only);
#   * the Adreno kgsl vendor path (/sys/class/kgsl/kgsl: gpu_busy_percentage,
#     gpu_frequency, per-pid proc/<pid>/mem);
#   * the Mali platform fallback (/sys/devices/platform[*]mali* and their
#     devfreq children — harvested as GPU only when the class shows no GPU).
#
# NPU has no vendor path: an NPU appears only as a devfreq class entry whose
# name matches the collector's heuristic (npu/tpu tokens), so the class dump
# below is also the NPU evidence.
#
# POSIX sh ONLY — no bashisms. Runs under:
#   adb shell < scripts/probe_gpu_npu.sh        (device / emulator)
#   sh scripts/probe_gpu_npu.sh                 (host, e.g. VM server)
#
# Output is markdown; append it per device to docs/CAPABILITIES.md:
#   adb shell < scripts/probe_gpu_npu.sh >> docs/CAPABILITIES.md
#
# NOTE: this script embeds no device-identifying information of its own; it
# only reports what the target kernel exposes at run time.

PROBE_VERSION=1

# Sysfs root override (test hook): defaults to the real /sys. Set
# PGN_SYS_ROOT to a fake tree to exercise the dump logic off-device.
PGN_SYS_ROOT=${PGN_SYS_ROOT:-/sys}

# ---------------------------------------------------------------------------
# helpers (no `local` — not POSIX; pgn_-prefixed globals instead)
# ---------------------------------------------------------------------------

pgn_section() {
    printf '\n## %s\n\n' "$1"
}

# pgn_node <path> [lines]
# Print readability (test -r) plus the first `lines` lines (default 3).
# NOTE: /sys files report size 0 via stat, so `-s` cannot be used to detect
# emptiness — we capture head's output and test that instead.
pgn_node() {
    pgn_n_path=$1
    pgn_n_lines=$2
    [ -n "$pgn_n_lines" ] || pgn_n_lines=3
    if [ -r "$pgn_n_path" ]; then
        printf '%s: READABLE\n' "- $pgn_n_path"
        pgn_n_body=$(head -n "$pgn_n_lines" "$pgn_n_path" 2>/dev/null)
        if [ -n "$pgn_n_body" ]; then
            printf '%s\n' "$pgn_n_body" | sed 's/^/    /'
        else
            printf '    (no content returned)\n'
        fi
    else
        printf '%s: NOT readable or missing\n' "- $pgn_n_path"
    fi
}

# pgn_kv <key> <value>
pgn_kv() {
    printf '%s: %s\n' "- $1" "$2"
}

# pgn_list_dir <dir>
# One-line listing of a directory's entries (names only, dirs marked with /).
# Pure glob — no external `ls`. Name extraction uses parameter expansion, so
# it works even when basename is absent.
pgn_list_dir() {
    pgn_ld_dir=$1
    if [ ! -d "$pgn_ld_dir" ]; then
        printf '    (missing: %s)\n' "$pgn_ld_dir"
        return 0
    fi
    pgn_ld_found=0
    for pgn_ld_entry in "$pgn_ld_dir"/*; do
        [ -e "$pgn_ld_entry" ] || continue
        pgn_ld_found=1
        pgn_ld_name=${pgn_ld_entry#"$pgn_ld_dir"/}
        if [ -d "$pgn_ld_entry" ]; then
            printf '    %s/ (dir)\n' "$pgn_ld_name"
        else
            printf '    %s\n' "$pgn_ld_name"
        fi
    done
    [ "$pgn_ld_found" -eq 1 ] || printf '    (empty)\n'
}

# pgn_dump_devfreq_dev <device-dir>
# Dump every node the devfreq collector reads for one device directory.
pgn_dump_devfreq_dev() {
    pgn_dd_dir=$1
    pgn_node "$pgn_dd_dir/cur_freq" 1
    pgn_node "$pgn_dd_dir/min_freq" 1
    pgn_node "$pgn_dd_dir/max_freq" 1
    pgn_node "$pgn_dd_dir/available_frequencies" 1
    pgn_node "$pgn_dd_dir/cur_load" 1
    pgn_node "$pgn_dd_dir/trans_stat" 5
    pgn_node "$pgn_dd_dir/governor" 1
    # `state` is informational: the collector does not read it.
    if [ -e "$pgn_dd_dir/state" ]; then
        pgn_node "$pgn_dd_dir/state" 1
    fi
}

# ---------------------------------------------------------------------------
# header
# ---------------------------------------------------------------------------

printf '# GPU/NPU capability probe output\n\n'
printf 'probe version: %s\n' "$PROBE_VERSION"
if command -v date >/dev/null 2>&1; then
    pgn_kv 'utc timestamp' "$(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || printf '?')"
fi
if command -v uname >/dev/null 2>&1; then
    # Kernel release only — deliberately NOT `uname -a` (would embed hostname).
    pgn_kv 'kernel release' "$(uname -r 2>/dev/null || printf '?')"
fi

# ---------------------------------------------------------------------------
# SDK level (Android; absent on host)
# ---------------------------------------------------------------------------

pgn_section 'SDK / build level'
if command -v getprop >/dev/null 2>&1; then
    pgn_kv 'ro.build.version.sdk' "$(getprop ro.build.version.sdk 2>/dev/null || printf '?')"
    pgn_kv 'ro.build.version.release' "$(getprop ro.build.version.release 2>/dev/null || printf '?')"
else
    printf '(getprop not available — non-Android host?)\n'
fi

# ---------------------------------------------------------------------------
# devfreq class: the only vendor-neutral source (GPU/NPU/DDR/CPU classification
# happens on the app side from the entry names — see core/gpu_npu.cpp).
# ---------------------------------------------------------------------------

pgn_section 'devfreq class (/sys/class/devfreq)'
if [ -d "$PGN_SYS_ROOT"/class/devfreq ]; then
    pgn_df_count=0
    for pgn_df_entry in "$PGN_SYS_ROOT"/class/devfreq/*; do
        [ -e "$pgn_df_entry" ] || continue
        pgn_df_count=$((pgn_df_count + 1))
    done
    printf '  entry list:\n'
    pgn_list_dir "$PGN_SYS_ROOT"/class/devfreq
    if [ "$pgn_df_count" -gt 0 ]; then
        # Symlink targets: class entries point at the real device dirs;
        # resolving them here documents where the nodes actually live.
        printf '  resolved targets:\n'
        for pgn_df_entry in "$PGN_SYS_ROOT"/class/devfreq/*; do
            [ -e "$pgn_df_entry" ] || continue
            pgn_df_name=${pgn_df_entry#"$PGN_SYS_ROOT"/class/devfreq/}
            if [ -L "$pgn_df_entry" ]; then
                pgn_df_target=$(readlink "$pgn_df_entry" 2>/dev/null || printf '?')
                printf '    %s -> %s\n' "$pgn_df_name" "$pgn_df_target"
            else
                printf '    %s (not a symlink)\n' "$pgn_df_name"
            fi
        done
        printf '\n  per-device nodes (what the collector reads):\n'
        for pgn_df_entry in "$PGN_SYS_ROOT"/class/devfreq/*; do
            [ -d "$pgn_df_entry" ] || continue
            pgn_df_name=${pgn_df_entry#"$PGN_SYS_ROOT"/class/devfreq/}
            printf '  - device %s:\n' "$pgn_df_name"
            pgn_dump_devfreq_dev "$pgn_df_entry"
        done
    else
        printf '  (no entries)\n'
    fi
else
    printf '(no %s directory)\n' "$PGN_SYS_ROOT/class/devfreq"
fi
printf '\n'
printf 'Note: the app classifies entries by name tokens (gpu/adreno/kgsl/mali/pvr\n'
printf '= GPU; npu/tpu = NPU; ddr/dmc/mem = DDR; cpu = CPU; else other). An NPU\n'
printf 'device shows up here ONLY if its devfreq entry name matches those tokens.\n'

# ---------------------------------------------------------------------------
# Adreno kgsl vendor path (optional; absent on most devices)
# ---------------------------------------------------------------------------

pgn_section 'Adreno kgsl (/sys/class/kgsl/kgsl)'
if [ -d "$PGN_SYS_ROOT"/class/kgsl/kgsl ]; then
    printf '  directory list:\n'
    pgn_list_dir "$PGN_SYS_ROOT"/class/kgsl/kgsl
    pgn_node "$PGN_SYS_ROOT"/class/kgsl/kgsl/gpu_busy_percentage 1
    pgn_node "$PGN_SYS_ROOT"/class/kgsl/kgsl/gpu_frequency 1
    # Per-process GPU memory: numeric pid dirs only (mirrors the collector's
    # all-digits filter). Capped so a busy device cannot flood the dump.
    if [ -d "$PGN_SYS_ROOT"/class/kgsl/kgsl/proc ]; then
        printf '  per-pid memory (proc/<pid>/mem, numeric dirs, max 20 shown):\n'
        pgn_kgsl_pids=0
        for pgn_kgsl_pid in "$PGN_SYS_ROOT"/class/kgsl/kgsl/proc/*; do
            [ -d "$pgn_kgsl_pid" ] || continue
            pgn_kgsl_name=${pgn_kgsl_pid#"$PGN_SYS_ROOT"/class/kgsl/kgsl/proc/}
            case "$pgn_kgsl_name" in
                ''|*[!0-9]*) continue ;;
            esac
            pgn_kgsl_pids=$((pgn_kgsl_pids + 1))
            if [ "$pgn_kgsl_pids" -gt 20 ]; then
                printf '    (more than 20 numeric pid dirs; remaining omitted)\n'
                break
            fi
            pgn_node "$pgn_kgsl_pid/mem" 1
        done
        [ "$pgn_kgsl_pids" -gt 0 ] || printf '    (no numeric pid dirs)\n'
    else
        printf '  (no proc/ subdirectory)\n'
    fi
else
    printf '(no %s directory)\n' "$PGN_SYS_ROOT/class/kgsl/kgsl"
fi

# ---------------------------------------------------------------------------
# Mali platform fallback (optional; used only when the class shows no GPU)
# ---------------------------------------------------------------------------

pgn_section 'Mali platform fallback (devices/platform[*]mali*, incl. soc/)'
# Case-insensitive name match via lowercase transform — mirrors the core
# heuristic (contains_ci); shell globs are case-sensitive.
pgn_mali_found=0
for pgn_mali_base in "$PGN_SYS_ROOT"/devices/platform "$PGN_SYS_ROOT"/devices/platform/soc; do
    [ -d "$pgn_mali_base" ] || continue
    for pgn_mali_plat in "$pgn_mali_base"/*; do
        [ -d "$pgn_mali_plat" ] || continue
        pgn_mali_name=${pgn_mali_plat#"$pgn_mali_base"/}
        pgn_mali_low=$(printf '%s' "$pgn_mali_name" | tr 'A-Z' 'a-z')
        case "$pgn_mali_low" in
            *mali*) ;;
            *) continue ;;
        esac
        pgn_mali_found=1
        printf '%s: mali platform dir\n' "- $pgn_mali_plat"
        printf '  children:\n'
        pgn_list_dir "$pgn_mali_plat"
        if [ -d "$pgn_mali_plat/devfreq" ]; then
            printf '  devfreq children (harvested as GPU only when the class shows no GPU):\n'
            for pgn_mali_child in "$pgn_mali_plat/devfreq"/*; do
                [ -d "$pgn_mali_child" ] || continue
                pgn_mali_child_name=${pgn_mali_child#"$pgn_mali_plat/devfreq"/}
                printf '  - device %s:%s:\n' "$pgn_mali_name" "$pgn_mali_child_name"
                pgn_dump_devfreq_dev "$pgn_mali_child"
            done
        else
            printf '  (no devfreq subdirectory)\n'
        fi
    done
done
[ "$pgn_mali_found" -eq 1 ] || printf '(no mali-named platform dirs)\n'

printf '\n'
printf 'probe complete.\n'
exit 0
