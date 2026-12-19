# Capability probe results

Per-device probe output (scripts/probe.sh) is appended here. Format:
`## <target label> — <date>` followed by the probe dump. No personal data.

## API 37.2 emulator (x86_64, headless) — 2026-12-19

Findings: `/proc/swaps` NOT readable (zram swap visible via meminfo SwapTotal only); cpufreq reports dummy values on the emulator (scaling_cur/max = 1/2 kHz — QEMU artifact, real values on physical devices); thermal_zone0 present but type/temp unreadable (no sensors); `/proc/net/tcp` header-only at probe time; hidepid=invisible, 300 numeric pids visible to the privileged adb shell. All handled by the graceful-degradation readers (SPEC §7).

```
# Capability probe output

probe version: 1
- utc timestamp: 2026-12-19T19:33:37Z
- kernel release: 6.12.81-android16-6-g4f69fc7b210c-ab16167562

## SDK / build level

- ro.build.version.sdk: 37
- ro.build.version.release: 17

## proc mount / hidepid

    proc on /proc type proc (rw,relatime,gid=3009,hidepid=invisible)
    proc on /proc type proc (rw,relatime,gid=3009,hidepid=invisible)

Note: this probe runs with the privileges of its shell (adb shell holds
AID_READPROC on Android 8+); an unprivileged app may see fewer pids.
- numeric /proc entries visible to this shell: 300

## CPU: /proc/stat

- /proc/stat: READABLE
    cpu  23255 2363 41807 3983469 1143 1570 7896 853 0 0
    cpu0 5819 562 10410 996270 343 474 3990 184 0 0
    ctxt/intr lines:
      intr 8185974 627 11 0 0 8 0 0 0 1 0 3 403 3 0 0 0 0 0 0 0 0 2440 0 0 0 1
      ctxt 11396041

## CPU: load average (/proc/loadavg)

- /proc/loadavg: READABLE
    0.08 0.12 0.09 1/1701 28308

## CPU: uptime (/proc/uptime)

- /proc/uptime: READABLE
    10193.89 39834.98

## Memory: /proc/meminfo (§7 keys)

- /proc/meminfo: READABLE
    MemTotal:        4006176 kB
    MemFree:         1168192 kB
    MemAvailable:    2714456 kB
    Buffers:          377016 kB
    Cached:          1413708 kB
    SwapTotal:       3004628 kB
    SwapFree:        2872548 kB
    Shmem:              8568 kB
    SReclaimable:      56024 kB
    Committed_AS:   57806576 kB

## Memory: /proc/vmstat (paging counters)

- /proc/vmstat: READABLE
    pgpgin 2202182
    pgpgout 905192
    pswpin 13235
    pswpout 44440
    pgfault 9007082
    pgmajfault 21376

## Memory: swap (/proc/swaps)

- /proc/swaps: NOT readable or missing

## Network: /proc/net/dev

- /proc/net/dev: READABLE
  interfaces:
    - lo
    - dummy0
    - ifb0
    - ifb1
    - tunl0
    - gre0
    - gretap0
    - erspan0
    - ip_vti0
    - ip6_vti0
    - sit0
    - ip6tnl0
    - ip6gre0
    - hwsim0
    - eth0
    - wlan0
    - thread-wpan

## Network: /proc/net/tcp

- /proc/net/tcp: READABLE
      sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode                                                     

## Per-process nodes (self = this probe process)

- /proc/self/status: READABLE
    Name:	sh
- /proc/self/stat: READABLE
    28267 (sh) R 523 28267 28267 0 -1 4194304 2805 36546 0 1 1 3 37 37 20 0 1 0 1019350 11054780416 927 18446744073709551615 110367223857152 110367224105328 140733514223936 0 0 0 0 0 1208083711 0 0 0 17 1 0 0 0 0 0 110367224135680 110367224136344 110368013733888 140733514230107 140733514230123 140733514230123 140733514235881 0
- /proc/self/comm: READABLE
    sh
- /proc/self/cmdline: READABLE
    -/system/bin/sh
  VmRSS line:
    VmRSS:	    3856 kB

## cpufreq policies

- /sys/devices/system/cpu/cpufreq/policy0
    scaling_cur_freq: 1
    scaling_max_freq: 2
    scaling_governor: schedutil
    related_cpus: 0
- /sys/devices/system/cpu/cpufreq/policy1
    scaling_cur_freq: 1
    scaling_max_freq: 2
    scaling_governor: schedutil
    related_cpus: 1
- /sys/devices/system/cpu/cpufreq/policy2
    scaling_cur_freq: 1
    scaling_max_freq: 2
    scaling_governor: schedutil
    related_cpus: 2
- /sys/devices/system/cpu/cpufreq/policy3
    scaling_cur_freq: 1
    scaling_max_freq: 2
    scaling_governor: schedutil
    related_cpus: 3

per-cpu cpufreq symlink check (cpu0):
    /sys/devices/system/cpu/cpu0/cpufreq: present
    scaling_cur_freq: READABLE
    scaling_max_freq: READABLE
    scaling_governor: READABLE

## thermal zones

- /sys/class/thermal/thermal_zone0: type=? temp=?

probe complete.
```

## API 37.2 emulator — app-uid context check (run-as) — 2026-12-19

Follow-up to the probe above, which ran as the privileged adb shell
(AID_READPROC gid 3009) and therefore OVERSTATES what an unprivileged app
can read. App-uid context (via `run-as`, debug build):

- `/proc/net/dev` and `/proc/net/tcp`: **Permission denied** — SELinux labels
  `proc_net` / `proc_net_tcp_udp` block app domains (DAC mode 0444 is
  irrelevant); `/sys/class/net/*/statistics` likewise denied. The shell CAN
  read them. => The NET collectors' /proc sources are unavailable to the app
  on API 37; aggregate rates need another source (candidate: TrafficStats via
  the documented JNI escape hatch — decision pending). Per-interface rows and
  the established-TCP count degrade to "-" per SPEC §7 until then.
- `/proc/<pid>/stat` of same-uid processes IS readable => the PROC tab works,
  showing exactly the honest hidepid scope (own UID only).
- Caveat: the run-as context KEEPS gid 3009 (sees all pids) — do not use
  run-as to judge the app's own pid view; only for node-readability checks.
- Physical-device probes (GrapheneOS Pixel, Samsung XCover) still pending per
  milestone plan; SELinux policy may differ per OEM kernel.

