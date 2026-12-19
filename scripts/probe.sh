#!/usr/bin/env sh
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# OpenMonitor capability probe (SPEC.md sections 7 + 10).
#
# Dumps readability + content samples of every /proc and /sys node the core
# collectors use, plus the hidepid/mount situation, SDK level, thermal zone
# list, cpufreq policy list and network interface list.
#
# POSIX sh ONLY — no bashisms. Runs under:
#   adb shell < scripts/probe.sh        (device / emulator)
#   sh scripts/probe.sh                 (host, e.g. VM server)
#
# Output is markdown; append it per device to docs/CAPABILITIES.md:
#   adb shell < scripts/probe.sh >> docs/CAPABILITIES.md
#
# NOTE: this script embeds no device-identifying information of its own; it
# only reports what the target kernel exposes at run time.

PROBE_VERSION=1

# ---------------------------------------------------------------------------
# helpers (no `local` — not POSIX; prefixed globals instead)
# ---------------------------------------------------------------------------

pr_section() {
    printf '\n## %s\n\n' "$1"
}

# pr_node <path> [lines]
# Print readability (test -r) plus the first `lines` lines (default 3).
# NOTE: /proc and /sys files report size 0 via stat, so `-s` cannot be used
# to detect emptiness — we capture head's output and test that instead.
pr_node() {
    prn_path=$1
    prn_lines=$2
    [ -n "$prn_lines" ] || prn_lines=3
    if [ -r "$prn_path" ]; then
        printf '%s: READABLE\n' "- $prn_path"
        prn_body=$(head -n "$prn_lines" "$prn_path" 2>/dev/null)
        if [ -n "$prn_body" ]; then
            printf '%s\n' "$prn_body" | sed 's/^/    /'
        else
            printf '    (no content returned)\n'
        fi
    else
        printf '%s: NOT readable or missing\n' "- $prn_path"
    fi
}

# pr_kv <key> <value>
pr_kv() {
    printf '%s: %s\n' "- $1" "$2"
}

# ---------------------------------------------------------------------------
# header
# ---------------------------------------------------------------------------

printf '# Capability probe output\n\n'
printf 'probe version: %s\n' "$PROBE_VERSION"
if command -v date >/dev/null 2>&1; then
    pr_kv 'utc timestamp' "$(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || printf '?')"
fi
if command -v uname >/dev/null 2>&1; then
    # Kernel release only — deliberately NOT `uname -a` (would embed hostname).
    pr_kv 'kernel release' "$(uname -r 2>/dev/null || printf '?')"
fi

# ---------------------------------------------------------------------------
# SDK level (Android; absent on host)
# ---------------------------------------------------------------------------

pr_section 'SDK / build level'
if command -v getprop >/dev/null 2>&1; then
    pr_kv 'ro.build.version.sdk' "$(getprop ro.build.version.sdk 2>/dev/null || printf '?')"
    pr_kv 'ro.build.version.release' "$(getprop ro.build.version.release 2>/dev/null || printf '?')"
else
    printf '(getprop not available — non-Android host?)\n'
fi

# ---------------------------------------------------------------------------
# proc mount + hidepid (SPEC §7.4 process visibility)
# ---------------------------------------------------------------------------

pr_section 'proc mount / hidepid'
# Capture first, then test non-emptiness: a pipeline's exit status is the
# LAST command's (sed succeeds on empty input), so `grep | sed && found=1`
# would misreport "found" when grep matched nothing. Match only lines whose
# mount point IS /proc (not /proc/sys/... etc.).
prn_proc_mount=$(mount 2>/dev/null | grep -E '(^|[[:space:]])/proc([[:space:]]|$)')
if [ -z "$prn_proc_mount" ] && [ -r /proc/mounts ]; then
    prn_proc_mount=$(grep -E '(^|[[:space:]])/proc([[:space:]]|$)' /proc/mounts 2>/dev/null)
fi
if [ -n "$prn_proc_mount" ]; then
    printf '%s\n' "$prn_proc_mount" | sed 's/^/    /'
else
    printf '    (no proc mount line found)\n'
fi
# hidepid option, if the kernel/mount exposes it. Use a case-glob match
# (pure POSIX) instead of `grep -o` (a GNU extension not guaranteed on
# toybox/mksh targets); the mount line itself carries the full option list.
case "$prn_proc_mount" in
    *hidepid=*)
        printf '%s\n' "$prn_proc_mount" | sed 's/^/    /'
        ;;
    *)
        if [ -r /proc/mounts ]; then
            prn_mounts_line=$(grep -E '(^|[[:space:]])/proc([[:space:]]|$)' /proc/mounts 2>/dev/null)
            case "$prn_mounts_line" in
                *hidepid=*) printf '%s\n' "$prn_mounts_line" | sed 's/^/    /' ;;
                *) printf '    (no hidepid= option visible)\n' ;;
            esac
        else
            printf '    (no hidepid= option visible)\n'
        fi
        ;;
esac
printf '\n'
printf 'Note: this probe runs with the privileges of its shell (adb shell holds\n'
printf 'AID_READPROC on Android 8+); an unprivileged app may see fewer pids.\n'
prn_pidcount=$(ls /proc 2>/dev/null | grep -c '^[0-9][0-9]*$')
pr_kv 'numeric /proc entries visible to this shell' "${prn_pidcount:-?}"

# ---------------------------------------------------------------------------
# §7 data-source nodes: readability + first lines
# ---------------------------------------------------------------------------

pr_section 'CPU: /proc/stat'
pr_node /proc/stat 2
printf '    ctxt/intr lines:\n'
if [ -r /proc/stat ]; then
    grep -E '^(ctxt|intr) ' /proc/stat 2>/dev/null | cut -c1-72 | sed 's/^/      /'
else
    printf '      (unreadable)\n'
fi

pr_section 'CPU: load average (/proc/loadavg)'
pr_node /proc/loadavg 1

pr_section 'CPU: uptime (/proc/uptime)'
pr_node /proc/uptime 1

pr_section 'Memory: /proc/meminfo (§7 keys)'
if [ -r /proc/meminfo ]; then
    printf '%s\n' '- /proc/meminfo: READABLE'
    grep -E '^(MemTotal|MemFree|MemAvailable|Buffers|Cached|SReclaimable|Shmem|Committed_AS|SwapTotal|SwapFree):' \
        /proc/meminfo 2>/dev/null | sed 's/^/    /'
else
    printf '%s\n' '- /proc/meminfo: NOT readable or missing'
fi

pr_section 'Memory: /proc/vmstat (paging counters)'
if [ -r /proc/vmstat ]; then
    printf '%s\n' '- /proc/vmstat: READABLE'
    grep -E '^(pgpgin|pgpgout|pswpin|pswpout|pgfault|pgmajfault) ' \
        /proc/vmstat 2>/dev/null | sed 's/^/    /'
else
    printf '%s\n' '- /proc/vmstat: NOT readable or missing'
fi

pr_section 'Memory: swap (/proc/swaps)'
pr_node /proc/swaps 5

pr_section 'Network: /proc/net/dev'
if [ -r /proc/net/dev ]; then
    printf '%s\n' '- /proc/net/dev: READABLE'
    printf '  interfaces:\n'
    tail -n +3 /proc/net/dev 2>/dev/null | cut -d: -f1 | tr -d ' ' | sed '/^$/d; s/^/    - /'
else
    printf '%s\n' '- /proc/net/dev: NOT readable or missing'
fi

pr_section 'Network: /proc/net/tcp'
pr_node /proc/net/tcp 2

pr_section 'Per-process nodes (self = this probe process)'
# IMPORTANT: /proc/<pid>/cmdline & friends are LIVE views of that process.
# All reads below use shell builtins (read/printf) so the opening process IS
# the probe shell — no fork+exec of an external reader, which would change
# the view (an exec'd helper sees its own argv/comm instead). On-device the
# app reads /proc/<pid>/* for its own pids the same way (C++ core).
for prn_pnode in status stat comm cmdline; do
    prn_ppath="/proc/self/$prn_pnode"
    if [ -r "$prn_ppath" ]; then
        printf '%s: READABLE\n' "- $prn_ppath"
        prn_line=''
        # cmdline has no trailing newline and is NUL-separated; read still
        # returns the content (NUL separators are dropped by the shell).
        IFS= read -r prn_line < "$prn_ppath" 2>/dev/null
        printf '    %s\n' "$prn_line"
    else
        printf '%s: NOT readable or missing\n' "- $prn_ppath"
    fi
done
# VmRSS line from status (builtin read loop, still this process).
if [ -r /proc/self/status ]; then
    printf '  VmRSS line:\n'
    while IFS= read -r prn_l; do
        case "$prn_l" in
            VmRSS*) printf '    %s\n' "$prn_l" ;;
        esac
    done < /proc/self/status
fi

# ---------------------------------------------------------------------------
# cpufreq (SPEC §7): policy list + per-policy node readability
# ---------------------------------------------------------------------------

pr_section 'cpufreq policies'
prn_cpufreq_found=0
for prn_pol in /sys/devices/system/cpu/cpufreq/policy*; do
    [ -d "$prn_pol" ] || continue
    prn_cpufreq_found=1
    printf '%s\n' "- $prn_pol"
    for prn_node in scaling_cur_freq scaling_max_freq scaling_governor related_cpus; do
        if [ -r "$prn_pol/$prn_node" ]; then
            printf '    %s: %s\n' "$prn_node" "$(head -c 64 "$prn_pol/$prn_node" 2>/dev/null | tr -d '\n')"
        else
            printf '    %s: NOT readable\n' "$prn_node"
        fi
    done
done
[ "$prn_cpufreq_found" -eq 1 ] || printf '(no /sys/devices/system/cpu/cpufreq/policy* dirs)\n'
printf '\n'
printf 'per-cpu cpufreq symlink check (cpu0):\n'
if [ -e /sys/devices/system/cpu/cpu0/cpufreq ]; then
    printf '    /sys/devices/system/cpu/cpu0/cpufreq: present\n'
    for prn_node in scaling_cur_freq scaling_max_freq scaling_governor; do
        if [ -r "/sys/devices/system/cpu/cpu0/cpufreq/$prn_node" ]; then
            printf '    %s: READABLE\n' "$prn_node"
        else
            printf '    %s: NOT readable\n' "$prn_node"
        fi
    done
else
    printf '    /sys/devices/system/cpu/cpu0/cpufreq: missing\n'
fi

# ---------------------------------------------------------------------------
# thermal zones (SPEC §7)
# ---------------------------------------------------------------------------

pr_section 'thermal zones'
prn_thermal_found=0
for prn_tz in /sys/class/thermal/thermal_zone*; do
    [ -d "$prn_tz" ] || continue
    prn_thermal_found=1
    prn_ttype=$(cat "$prn_tz/type" 2>/dev/null || printf '?')
    prn_ttemp=$(cat "$prn_tz/temp" 2>/dev/null || printf '?')
    printf '%s: type=%s temp=%s' "- $prn_tz" "$prn_ttype" "$prn_ttemp"
    # Mark cpu/soc-relevant zones. Lowercase first so the match is truly
    # case-insensitive (mirrors the core filter in core/cpu.cpp).
    prn_tlow=$(printf '%s' "$prn_ttype" | tr 'A-Z' 'a-z')
    case "$prn_tlow" in
        *cpu*|*soc*) printf '  [cpu/soc-relevant]' ;;
    esac
    printf '\n'
done
[ "$prn_thermal_found" -eq 1 ] || printf '(no /sys/class/thermal/thermal_zone* dirs)\n'

printf '\n'
printf 'probe complete.\n'
exit 0