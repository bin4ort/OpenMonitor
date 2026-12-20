<!-- SPDX-License-Identifier: GPL-3.0-only -->
<!-- SPDX-FileCopyrightText: 2026 OpenMonitor contributors -->

# Fake network state QA (issue #13)

How to produce realistic FAKE network states on the project's QA emulators,
what the platform actually allows (honest capability matrix), the evidence
behind every claim, and the reproduction steps. Companion tool:
`scripts/net_state.sh`.

Scope: the two assigned QA emulators only — `emulator-5554` (AVD1
`openmonitor`) and `emulator-5558` (`coreqa-4c`), both running the
`android-37.2/default/x86_64` system image. No other emulator, no tunnels
beyond what is documented here, no repo source changes.

Verified: 2026-12-20.

## Environment (verified facts)

| fact | value | how checked |
|---|---|---|
| emulator version | 37.3.10 | `adb version` / emulator banner |
| adb version | 37.0.3 | `adb version` |
| system image | `android-37.2/default/x86_64` | AVD config + `getprop` |
| guest SDK / release | `ro.build.version.sdk=37`, `ro.build.version.release=17` (Android 17) | `getprop` |
| fake SIM | single subscription: `subId=1`, `simSlotIndex=0`, type `LOCAL_SIM`, carrier T-Mobile, `mcc=310 mnc=260`, imsi `310260000000000`, number `+15551234567` (fictional 555-number), iccId `89860318640220133897` | `dumpsys isub`, `getprop gsm.sim.*` |
| SIM props | `gsm.sim.state=LOADED`, `gsm.sim.operator.numeric=310260`, `ro.telephony.default_network=33` | `getprop` |
| radio agent labels | `emulator-5554`: MOBILE agent shows `[NR]`; `emulator-5558`: shows `[LTE]` — the label is per-emulator/cosmetic, do not assert radio tech | `dumpsys connectivity` |

The SIM identity above is the emulator image's built-in fake carrier config.
The `+15551234567` number is a fictional 555-range number; nothing here is a
real subscriber identity.

## The emulator network is a fiction (architecture facts)

These facts govern everything below; every "works / does not work" verdict
in this document follows from them.

- **slirp user-mode networking carries ALL real traffic**, regardless of what
  the emulated radio reports. `ping 8.8.8.8` succeeds even with
  `gsm data off` (verified, E1).
- The framework binds the **MOBILE NetworkAgent to `eth0`** and the **WIFI
  NetworkAgent to `wlan0`**. Both interfaces live on the same slirp subnet
  `10.0.2.0/24` (`eth0` = `10.0.2.15`, `wlan0` = a dynamic `10.0.2.x` DHCP
  lease).
- **The emulated modem has no kernel network interface.** No `rmnet*` (or
  any other) netdev ever appears or disappears when cellular state changes
  (verified across all data states, E1–E2). Cellular state knobs change
  *framework-reported* state, not the kernel topology.
- **Routing is policy-based.** The main table has no usable default; the real
  defaults live in per-network tables:

  ```
  default via 10.0.2.2 dev eth0  table 1015   (MOBILE agent)
  default via 10.0.2.2 dev wlan0 table 1016   (WIFI agent)
  default dev dummy0 table 1002               (framework internal; no IPv4 egress)
  ```

  Consequence: `ip route show default` (main table) is misleading for QA;
  use `ip route show table all | grep default`. An empty result from that
  means truly offline.
- Egress probe: `ip route get 8.8.8.8` → e.g. `via 10.0.2.2 dev wlan0 table
  1016 src 10.0.2.21` — i.e. the *currently preferred* agent's interface.
- The emulated WiFi AP is **fixed**: SSID `AndroidWifi`, BSSID
  `02:15:b2:00:00:01`, open security, RSSI -50 dBm, 2437 MHz (ch 6). There
  is no configurable AP: `cmd wifi` offers `connect-network`, but with no
  way to define a network it cannot be used to join anything custom.

## Using `scripts/net_state.sh`

```
scripts/net_state.sh SERIAL <subcommand> [args]
```

`SERIAL` is an adb serial: `emulator-5554` / `emulator-5558` on the emulator
host, or a tunnel endpoint (e.g. `localhost:15555`) from a desktop.

| subcommand | surface | runs where |
|---|---|---|
| `status` | full report: telephony + agents + wifi + interfaces + default routes + counter delta | anywhere adb reaches the device |
| `interfaces` | `ip -br link` / `ip -br addr` + default routes | anywhere |
| `counters [SECS]` | `/proc/net/dev` snapshot (+delta over SECS, default `OM_WINDOW`=2) | anywhere |
| `data STATE` | `gsm data on\|off\|home\|roaming\|searching\|denied\|unregistered` | emulator host only (console) |
| `voice STATE` | same state set | emulator host only (console) |
| `signal RSSI [BER]` | `gsm signal` (RSSI 0..31 or 99; BER 0..7 or 99) | emulator host only (console) |
| `meter on\|off` | `gsm meter` | emulator host only (console) |
| `speed PROFILE` | `network speed` (gsm..5g, full, kbps, up:down) | emulator host only (console) |
| `delay MS` | `network delay` | emulator host only (console) |
| `wifi on\|off` | `svc wifi enable\|disable` | anywhere |
| `airplane on\|off` | `cmd connectivity airplane-mode` | anywhere |
| `restore` | all of the above back to observed defaults | anywhere (console parts skipped with guidance if unreachable) |

Environment: `OM_ADB` (adb binary; on the emulator host
`$HOME/android-sdk/platform-tools/adb`), `OM_WINDOW` (counter-delta seconds,
default 2), `OM_SIGNAL_RSSI` (default rssi for `restore`, 30).

Two operational notes:

1. **Console subcommands need the emulator host.** `adb emu` does not work
   over ssh tunnels (platform fact, AGENTS.md). The script probes
   `adb emu help` and prints guidance instead of failing silently.
2. **The script is pipe-safe.** Every adb invocation uses `</dev/null`, so
   `ssh <host> 'OM_ADB=... bash -s -- SERIAL status' < scripts/net_state.sh`
   works. Without that, `adb shell` drains the script's own stdin and bash
   exits silently at EOF (hit this during development — documented so nobody
   "fixes" it back).

Every state-changing subcommand prints a `VERDICT: PASS/FAIL` line and exits
non-zero on failure, so it is CI-friendly.

## Capability matrix

| # | state / knob | command surface | verdict on API 37 emulator | app-visible? | evidence |
|---|---|---|---|---|---|
| 1 | mobile data on/off | `adb emu gsm data on\|off` | **works** (framework state); no netdev change; real traffic unaffected (slirp) | framework state yes; traffic no | E1 |
| 2 | registration states home/roaming/searching/denied/unregistered | `adb emu gsm data <state>` | **all work**; agent goes CONNECTED (home) / SUSPENDED (others) | yes (ConnectivityAgent state) | E2 |
| 3 | voice states (same set) | `adb emu gsm voice <state>` | **works** (home/roaming verified; others accepted by the same mechanism) | yes | E2 |
| 4 | signal strength | `adb emu gsm signal RSSI BER` | **works but unstable**: 15 s update cycle; rssi→ssRsrp mapping non-monotonic and drifting (same rssi=30 observed at -59..-97 dBm, level 1..4) | yes (Telephony registry) | E3 |
| 5 | metered flag | `adb emu gsm meter on\|off` | **works**; `TEMPORARILY_NOT_METERED` appears/disappears in MOBILE caps; propagation not instantaneous (~15 s) | yes (NetworkCapabilities) | E4 |
| 6 | link speed profile | `adb emu network speed <profile>` | **reported-state knob only** — `network status` rates change; agent link bandwidth and real throughput do NOT | reported yes; real no | E5 |
| 7 | link delay | `adb emu network delay MS` | **reported-state knob only** — latency fields change; verified NOT to shape real traffic (delay 200 → ping RTT ~19 ms unchanged) | reported yes; real no | E5 |
| 8 | WiFi on/off | `svc wifi enable\|disable` (framework; **no console `wifi` command exists**) | **works**: real wlan0 attach/detach, WIFI agent appears/disappears, fresh DHCP lease on re-enable | yes | E6 |
| 9 | configurable WiFi AP / custom SSID | — | **does not work**: emulated AP is fixed (`AndroidWifi`, open); no AP-definition knob | n/a | E6 |
| 10 | airplane mode | `cmd connectivity airplane-mode enable\|disable` | **works**: strongest offline — all agents gone, eth0+wlan0 down, per-network default routes removed, traffic unreachable | yes | E9 |
| 11 | secondary SIM / multi-SIM | — | **impossible**: exactly one subscription; no AVD/console/`cmd phone` knob (details + real-device path below) | n/a | E7 |
| 12 | SMS / voice calls | `adb emu sms`, `gsm call` etc. exist in console | **out of scope, untested** — no telephony UI testing in this workstream | n/a | — |

"app-visible" = what an unprivileged OpenMonitor install could observe given
the issue #2 source decision (see *App-visibility caveat* below).

## Evidence log

All commands run against `emulator-5554` unless stated; outputs trimmed.
Every experiment was restored afterwards; final state = observed defaults
(E10). `emulator-5558` was used read-only (status/interfaces/counters +
idempotent `wifi on`), never mutated.

### E1 — mobile data on/off, and why it does not isolate traffic

```
adb -s emulator-5554 emu gsm data off        -> OK
adb -s emulator-5554 emu gsm status          -> gsm data state: unregistered
dumpsys telephony.registry | grep mDataConnectionState
                                              -> mDataConnectionState=3   (SUSPENDED)
dumpsys connectivity | grep 'ni{MOBILE'       -> ni{MOBILE[NR] SUSPENDED
ip -br link                                   -> unchanged: eth0 UP, wlan0 UP, no rmnet*
ping -c 3 8.8.8.8                             -> STILL SUCCEEDS (slirp carries it)
adb -s emulator-5554 emu gsm data on         -> OK
dumpsys telephony.registry                    -> mDataConnectionState=2   (CONNECTED)
dumpsys connectivity | grep 'ni{MOBILE'       -> ni{MOBILE[NR] CONNECTED
```

Data connection state codes observed: `0=DISCONNECTED`, `2=CONNECTED`,
`3=SUSPENDED`. **Key QA consequence:** `gsm data off` is a *reported-state*
event only — real traffic keeps flowing. The only state that truly tears
connectivity down is airplane mode (E9).

### E2 — registration states (data + voice)

```
adb -s emulator-5554 emu gsm data roaming     -> OK
emu gsm status                                -> gsm data state: roaming
dumpsys telephony.registry                    -> reg=0 conn=2 (roaming still IN-service here)
adb -s emulator-5554 emu gsm data searching   -> OK ; gsm status: searching ; reg=1 conn=3 ; agent SUSPENDED
adb -s emulator-5554 emu gsm data denied      -> OK ; gsm status: denied    ; reg=1 conn=3 ; agent SUSPENDED
adb -s emulator-5554 emu gsm data unregistered-> OK ; gsm status: unregistered; reg=1 conn=3 ; agent SUSPENDED
adb -s emulator-5554 emu gsm data home        -> OK ; gsm status: home      ; reg=0 conn=2 ; agent CONNECTED
adb -s emulator-5554 emu gsm voice roaming    -> OK ; gsm status: voice roaming
adb -s emulator-5554 emu gsm voice home       -> OK (restored)
```

Observed `mDataRegState` mapping: `home` → `0` (in-service),
`searching`/`denied`/`unregistered` → `1` (out-of-service). Voice states use
the same state vocabulary; home/roaming verified end-to-end, the rest are
accepted by the identical console mechanism (not individually re-verified).

### E3 — signal strength: works, but never assert exact values

```
adb -s emulator-5554 emu gsm signal 25 0      -> OK   (applies next ~15 s cycle)
sleep 16
dumpsys telephony.registry | grep -oE 'mNr=CellSignalStrengthNr:\{[^}]*\}'
   -> ssRsrp = -88 level = 2
adb -s emulator-5554 emu gsm signal 30 0      -> OK   (restore: 30 = observed default rssi)
```

Readings taken at the SAME `rssi=30` setting across one QA session:
`-59/level 4`, `-78/3`, `-92/1`, `-73/3`, `-97/1`. The mapping is
non-monotonic and drifts between reads; there is also a ~15 s update cycle
(`gsm signal` takes effect on the next cycle — wait ≥16 s before reading).
**QA rule: assert ranges/plausibility, never exact dBm or level values.**
`gsm signal-profile` (a named-strength alternative) exists in the console but
was not evaluated.

### E4 — metered flag

```
# baseline: MOBILE caps include TEMPORARILY_NOT_METERED
dumpsys connectivity | tr -d '\r' | grep 'MOBILE' | grep -oE 'Capabilities: [A-Za-z_&|]+'
adb -s emulator-5554 emu gsm meter on         -> OK
   caps: TEMPORARILY_NOT_METERED GONE          (observed immediately)
adb -s emulator-5554 emu gsm meter off        -> OK
   caps: TEMPORARILY_NOT_METERED returns        (observed with delay in one run —
                                                 propagation is not instantaneous;
                                                 allow ~15 s before asserting)
```

### E5 — speed / delay are reported-state knobs only

```
adb -s emulator-5554 emu network speed gprs   -> OK
emu network status                             -> download 57600 bits/s, upload 28800 bits/s
adb -s emulator-5554 emu network delay 150    -> OK
emu network status                             -> minimum/maximum latency: 150 ms
# real traffic check:
ping -c 5 8.8.8.8   (with delay 200 set)      -> RTT ~19 ms, UNCHANGED
# restore:
adb -s emulator-5554 emu network speed full   -> OK ; rates back to 0/0 (unconfigured baseline)
adb -s emulator-5554 emu network delay 0      -> OK ; latency 0/0
```

The knobs change what `network status` (and the framework's reported
NetworkAgent link properties) advertise; they do NOT shape real packets and
do not change agent link bandwidth. Use them for UI/state QA, not for
throughput or latency realism.

### E6 — WiFi: real toggle, fixed AP, no console command

There is **no `wifi` command group** in the emulator console (`adb emu help`
lists `gsm`, `network`, `power`, `sms`, `phonenumber` — no wifi). The
framework toggle works from adb shell without root:

```
adb -s emulator-5554 shell svc wifi disable
   settings get global wifi_on            -> 0
   cmd wifi status                        -> "Wifi is disabled"
   dumpsys connectivity | grep 'ni{WIFI'  -> agent GONE
   ip -br addr                            -> wlan0 loses its IPv4 lease
   ping 8.8.8.8                           -> still succeeds via MOBILE agent (slirp)
adb -s emulator-5554 shell svc wifi enable
   settings get global wifi_on            -> 1
   cmd wifi status                        -> "Wifi is enabled" +
                                            Wifi is connected to "AndroidWifi"
   wlan0                                  -> fresh DHCP lease (observed .16 -> .21)
   dumpsys connectivity | grep 'ni{WIFI'  -> agent back, CONNECTED
```

The AP is fixed (`AndroidWifi`, open, BSSID `02:15:b2:00:00:01`, -50 dBm,
ch 6). `cmd wifi connect-network` exists but there is no AP-definition
knob, so custom-SSID QA is not possible on the emulator. Note the WIFI agent
re-registration after `svc wifi enable` takes a few seconds (DHCP + agent
validation) — allow ~5 s before asserting.

### E7 — multi-SIM: impossible on this platform (definitive)

```
dumpsys isub
   -> exactly ONE subscription: id=1, iccId=89860318640220133897,
      simSlotIndex=0, type=LOCAL_SIM, carrier T-Mobile,
      mcc=310 mnc=260, imsi=310260000000000, number=+15551234567
AVD config.ini        -> only hw.gsmModem=yes (single goldfish modem);
                        no sim / multi-sim knobs exist
adb emu help gsm      -> no SIM-management subcommands
cmd phone             -> only -s (IMS subscription); no multi-SIM hardware feature
```

**Verdict: a fake secondary SIM cannot be produced on the API 37 emulator.**
The goldfish modem exposes exactly one subscription and the platform offers
no knob to add a second. Honest options for multi-SIM QA:

1. **Real device (recommended path):** a physical DSDS handset (e.g. any
   recent Pixel/Samsung with dual-SIM) driven via `adb` — carrier/signal
   state then comes from the real modem, and OpenMonitor's NET/telephony
   readers can be QA'd against genuine multi-SIM data. This is flagged as
   the follow-up for issue #13 / in-flight ARM-phone emulation work.
2. **Unit-level fake:** inject fabricated subscription states in the host
   test suite (fixtures), not on the emulator.

### E8 — /proc/net/dev counters move with real traffic

```
# 10 pings over the preferred (WIFI) route:
wlan0 rx 190015 -> 191423  (+1408 B), tx 115182 -> 116822  (+1640 B)
eth0  unchanged              (route egresses wlan0, table 1016)
```

Deltas include background traffic (the script prints this caveat). For a
true zero-traffic baseline use airplane mode (E9). `scripts/net_state.sh
counters [SECS]` automates the snapshot+delta.

### E9 — airplane mode: the only true-offline state

```
adb -s emulator-5554 shell cmd connectivity airplane-mode enable
   settings get global airplane_mode_on  -> 1
   settings get global wifi_on           -> 3   (transient quirk — see pitfalls)
   dumpsys connectivity | grep 'ni{'     -> NO agents at all
   ip -br link                           -> eth0 DOWN, wlan0 DOWN
   ip route show table all | grep default-> per-network defaults (1015/1016) GONE
                                             (only the internal dummy0 entry remains;
                                              dummy0 has no IPv4 egress)
   ping 8.8.8.8                          -> "Network is unreachable"
adb -s emulator-5554 shell cmd connectivity airplane-mode disable
   -> everything restored: agents back, eth0/wlan0 UP with leases,
      default routes back, wifi_on=1
```

Bare `cmd connectivity airplane-mode` (no argument) prints the current
state. **Pitfall:** after a toggle the MOBILE agent re-registers as `[NR]`
instead of its previous `[LTE]` label (observed on 5554) — cosmetic; never
assert exact radio tech.

### E10 — final state: all defaults restored

After every experiment, `scripts/net_state.sh emulator-5554 restore` was run
and its post-restore `status` verified: `gsm voice home`, `gsm data home`,
`conn=2 CONNECTED`, metered flag `TEMPORARILY_NOT_METERED` present, speed
full / delay 0 (`network status` 0/0/0/0 + OK), signal rssi 30, `wifi_on=1`,
`airplane_mode_on=0`, both NetworkAgents CONNECTED, eth0 `10.0.2.15/24` +
wlan0 `10.0.2.x/24` UP, per-network default routes present. `VERDICT: PASS`.

Transients observed right after toggling (settle ~15 s before asserting):
data connection briefly `3 (SUSPENDED)`, and `TEMPORARILY_NOT_METERED` can
be absent for a short window after `gsm meter off`. `restore` now waits for
these to settle before its final status read.

`emulator-5558` baseline (untouched, verified read-only): same fake SIM
(T-Mobile 310260, LOADED), `gsm voice/data home`, `wifi_on=1`, MOBILE agent
labeled `[LTE]`, eth0 `52:54:00:12:34:56` `10.0.2.15/24`, wlan0
`02:15:b6:00:00:00` `10.0.2.17/24`, both agents CONNECTED. Note: 5558's
default MOBILE caps do **not** include `TEMPORARILY_NOT_METERED` (5554's do)
— the two QA emulators differ in their default metered flag, so don't assume
one emulator's baseline for the other.

## Platform pitfalls (hard-won)

1. **`adb emu` does not work over ssh tunnels** — run console commands on
   the emulator host (AGENTS.md platform fact). `adb shell` works anywhere
   adb reaches the device.
2. **`ip link show <dev>` fails with an adb-level "Permission denied"** on
   this image; `ip -br link` / `ip -br addr` are the reliable forms.
3. **`/sys/class/net/*/operstate` (and `/statistics`) reads are denied** —
   do not use sysfs net reads; use `ip -br` and `/proc/net/dev`.
4. **toybox `ping` rejects `-i 0.1` for non-root** — use the default
   interval or ≥0.2 s.
5. **`wifi_on` reads `3` transiently during airplane-mode enable** — do not
   assert `wifi_on ∈ {0,1}` mid-toggle.
6. **Radio-tech labels vary** (`[NR]` vs `[LTE]`, and across toggle cycles) —
   cosmetic; never assert exact radio tech.
7. **Signal values drift** (E3) and **data-conn/meter-flag transients**
   (E10) — settle/wait before asserting.
8. **Piped scripts:** `adb shell`/`adb emu` drain stdin, which eats the rest
   of a script fed via `bash -s` over ssh. `net_state.sh` pins `</dev/null`
   on every adb call; keep it that way.

## App-visibility caveat (issue #2)

All evidence in this document is **shell-side** (adb shell / run-as context).
An unprivileged OpenMonitor install **cannot** read `/proc/net/*` on API 37:
SELinux labels `proc_net` / `proc_net_tcp_udp` deny app domains (dontaudit —
no avc log ever appears); `/sys/class/net/*/statistics` likewise denied.
Details and probe output: `docs/CAPABILITIES.md` §"API 37.2 emulator —
app-uid context check".

Consequences for NET-tab QA with fake states:

- The fake states above change exactly what the **shell-side** collectors
  see (agents, caps, interfaces, routes, counters). They are fully usable
  for host-side verification and for QA of any collector that runs with
  shell privileges.
- For the **app-visible** aggregate rates, the candidate source is
  `TrafficStats` via the documented JNI escape hatch (issue #2 decision
  pending). Until then, per-interface rows and the TCP count degrade to "-"
  per SPEC §7 — fake states do not change that degradation.
- **Traffic isolation QA must use airplane mode**, not `gsm data off`: the
  slirp architecture means cellular state changes never stop real traffic
  (E1), so an app-visible "offline" test would fail unless airplane mode is
  used (E9).

## Honest gaps / what this workstream cannot do

- **No secondary SIM** (E7) — emulator platform limit; real-device DSDS path
  proposed above.
- **No configurable WiFi AP** (E6) — fixed `AndroidWifi`; custom-SSID/
  weak-signal-roaming QA needs a real AP or a retail device.
- **Speed/delay are cosmetic** (E5) — no real bandwidth/latency shaping;
  genuine slow-network QA needs `tc`/netem on the host or a retail device.
- **Cellular state does not isolate traffic** (E1) — slirp carries everything;
  only airplane mode is a true offline.
- **SMS / voice calls untested** — console groups exist (`sms`, `gsm call`)
  but telephony UI QA is out of scope here.
- **`gsm signal-profile`** (named signal strengths) not evaluated.

## Reproduction steps

On the emulator host (console commands require it):

```sh
A=$HOME/android-sdk/platform-tools/adb

# 1. baseline
$A -s emulator-5554 emu gsm status
$A -s emulator-5554 shell dumpsys connectivity | grep 'ni{'

# 2. fake states (each verified + restored by scripts/net_state.sh)
OM_ADB=$A scripts/net_state.sh emulator-5554 data roaming
OM_ADB=$A scripts/net_state.sh emulator-5554 signal 25 0   # wait >=16 s, then read
OM_ADB=$A scripts/net_state.sh emulator-5554 meter on
OM_ADB=$A scripts/net_state.sh emulator-5554 speed gprs
OM_ADB=$A scripts/net_state.sh emulator-5554 delay 150
OM_ADB=$A scripts/net_state.sh emulator-5554 wifi off
OM_ADB=$A scripts/net_state.sh emulator-5554 airplane on   # true offline
OM_ADB=$A scripts/net_state.sh emulator-5554 airplane off

# 3. restore everything + verify
OM_ADB=$A scripts/net_state.sh emulator-5554 restore       # ends with VERDICT: PASS
```

From a desktop over a tunnel, only the shell-side subcommands work
(`status`, `interfaces`, `counters`, `wifi`, `airplane`, `restore` minus
console parts):

```sh
OM_ADB=adb scripts/net_state.sh localhost:15555 status
```

## Appendix — emulator console command surface (verified)

`adb emu help` groups: `gsm`, `network`, `power`, `sms`, `phonenumber`
(no `wifi` group). Relevant sub-commands:

```
gsm list | call | busy | hold | accept | cancel     (call simulation — untested)
gsm data <state>          data connection state      (used here)
gsm meter <on|off>        meterness                  (used here)
gsm voice <state>         voice connection state     (used here)
gsm status                display GSM status         (used here)
gsm signal <rssi> <ber>   signal strength            (used here)
gsm signal-profile        named signal profile       (not evaluated)
network status            dump network status        (used here)
network speed <profile>   reported link speed        (used here)
network delay <ms>        reported link latency      (used here)
network capture           dump network packets to file (untested)
```