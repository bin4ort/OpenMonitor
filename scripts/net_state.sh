#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# net_state.sh -- set/query FAKE network state on an Android emulator
# (issue #13: fake-network states for NET-tab QA).
#
# The emulator's network is a fiction layered on slirp: the framework binds
# the MOBILE NetworkAgent to eth0 and the WIFI agent to wlan0, and ALL real
# traffic egresses via slirp no matter what the emulated radio reports.
# This script drives the platform's own state knobs so QA can produce
# realistic-looking network states and honest capability evidence:
#
#   gsm data|voice|signal|meter     emulator console (emulated modem)
#   network speed|delay             emulator console (reported-state knobs)
#   svc wifi                        framework (real wlan0 attach/detach)
#   cmd connectivity airplane-mode  framework (real interface teardown)
#
# Subcommands:
#   status                 full status report: telephony + agents + wifi +
#                          interfaces + default routes + counter delta over
#                          a short window (OM_WINDOW s)
#   interfaces             ip -br link / ip -br addr + default routes
#   counters [SECS]        /proc/net/dev snapshot; with SECS (default
#                          OM_WINDOW) also the per-interface delta over
#                          SECS seconds. SECS=0: snapshot only.
#   data STATE             emulated data state: on|off|home|roaming|
#                          searching|denied|unregistered
#   voice STATE            emulated voice state (same state set)
#   signal RSSI [BER]      emulated signal strength (RSSI 0..31 or 99,
#                          BER 0..7 or 99). Applies on the next ~15 s
#                          update cycle; readings jitter -- see docs.
#   meter on|off           metered-network flag (off = unmetered baseline)
#   speed PROFILE          reported link speed: gsm|hscsd|gprs|umts|edge|
#                          hsdpa|lte|evdo|5g|full|<kbps>|<up>:<down>
#                          REPORTED-STATE knob only (see docs).
#   delay MS               reported link delay in ms. REPORTED ONLY --
#                          verified NOT to shape real traffic (see docs).
#   wifi on|off            framework wifi toggle (svc wifi enable|disable)
#   airplane on|off        airplane mode: the strongest offline state
#                          (agents gone, eth0/wlan0 down, no default routes)
#   restore                all states back to observed device defaults
#                          (data home, voice home, meter off, signal 30/0,
#                           speed full, delay 0, wifi on, airplane off)
#
# Where it runs:
#   shell-side subcommands (status, interfaces, counters, wifi, airplane,
#   and the wifi/airplane parts of restore) work anywhere adb reaches the
#   device -- including ssh-tunnel endpoints ("localhost:PORT").
#   console subcommands (data, voice, signal, meter, speed, delay) use
#   `adb emu`, which works ONLY on the emulator host: the console is not
#   reachable over ssh tunnels (platform fact, AGENTS.md). The script
#   probes `adb emu help` and prints guidance instead of failing silently.
#
# Usage: scripts/net_state.sh SERIAL <subcommand> [args]
#   SERIAL  adb serial: "emulator-5554" on the emulator host, or a tunnel
#           endpoint (e.g. "localhost:15555") from a desktop.
#
# Environment:
#   OM_ADB          adb binary (default: adb from PATH; on the emulator
#                   host: $HOME/android-sdk/platform-tools/adb)
#   OM_WINDOW       counter-delta window in seconds (default: 2)
#   OM_SIGNAL_RSSI  rssi used by `restore` (default: 30 -- observed device
#                   default). The rssi->ssRsrp mapping is NOT a stable
#                   function: the same rssi=30 has been observed producing
#                   ssRsrp -59..-97 dBm / level 1..4 across reads. Never
#                   assert exact signal values (see docs/NETWORK_QA.md).
#
# Exit: 0 on PASS, non-zero on FAIL (VERDICT line either way).
# No hostnames, IPs or usernames are embedded (SPEC.md section 8 hygiene).
set -uo pipefail   # NOT -e: run every check so the verdict is complete

SERIAL="${1:?usage: net_state.sh SERIAL <subcommand> [args] (see header)}"
SUB="${2:?usage: net_state.sh SERIAL <subcommand> [args] (see header)}"
shift 2

OM_ADB="${OM_ADB:-adb}"
OM_WINDOW="${OM_WINDOW:-2}"
OM_SIGNAL_RSSI="${OM_SIGNAL_RSSI:-30}"

failures=0
fail() { echo "net_state: FAIL: $*" >&2; failures=$((failures + 1)); }
ok()   { echo "net_state: $*"; }

# </dev/null is load-bearing: `adb shell`/`adb emu` drain stdin, which would
# eat the rest of the script when it is piped (e.g. `ssh host bash -s -- ...`).
adb_dev() { "$OM_ADB" -s "$SERIAL" "$@" </dev/null; }
# device shell output carries \r (pty); strip it everywhere
sh_dev() { adb_dev shell "$@" 2>&1 | tr -d '\r'; }
emu_dev() { adb_dev emu "$@" 2>&1 | tr -d '\r'; }

verdict() {
  if [ "$failures" -eq 0 ]; then
    echo "net_state: VERDICT: PASS"
    exit 0
  else
    echo "net_state: VERDICT: FAIL ($failures failure(s))" >&2
    exit 1
  fi
}

die() { fail "$*"; verdict; }

# --- state readers (shell-side; all verified on API 37 emulator) ------------
sim_state()      { sh_dev getprop gsm.sim.state; }
reg_state()      { sh_dev dumpsys telephony.registry | grep -oE 'mDataRegState=[0-9]+' | head -1 | sed 's/.*=//'; }
data_conn()      { sh_dev dumpsys telephony.registry | grep -oE 'mDataConnectionState=[0-9]+' | head -1 | sed 's/.*=//'; }
nr_signal() {
  local b
  b="$(sh_dev dumpsys telephony.registry | grep -oE 'mNr=CellSignalStrengthNr:\{[^}]*\}' | head -1)"
  if [ -z "$b" ]; then echo "(no NR signal block)"; return; fi
  printf '%s %s' "$(printf '%s' "$b" | grep -oE 'ssRsrp = -?[0-9]+')" \
                "$(printf '%s' "$b" | grep -oE 'level = [0-9]+')"
}
agents()         { sh_dev dumpsys connectivity | grep -oE 'ni\{(WIFI|MOBILE)[^ ]* [A-Z_]+' | head -6; }
mobile_caps()    { sh_dev dumpsys connectivity | grep 'MOBILE' | grep -oE 'Capabilities: [A-Za-z_&|]+' | head -2; }
wifi_flag()      { sh_dev settings get global wifi_on; }
airplane_flag()  { sh_dev settings get global airplane_mode_on; }
default_routes() { sh_dev ip route show table all | grep 'default ' | head -4; }

# counter snapshot: one line per interface: name rx_bytes rx_pkts tx_bytes tx_pkts
# (/proc/net/dev: after "iface:" the receive side is 8 columns, transmit 8;
#  tx bytes = field 10, tx packets = field 11 of the whitespace-split line)
counter_snap() {
  sh_dev cat /proc/net/dev | awk 'NF>=17 { n=$1; sub(/:$/,"",n); print n, $2, $3, $10, $11 }'
}

counter_delta() {
  awk '
    NR==FNR { rb[$1]=$2; rp[$1]=$3; tb[$1]=$4; tp[$1]=$5;
              if (!($1 in ord)) { ord[$1]=1; names[++n]=$1 } next }
    { if ($1 in ord) {
        printf "  %-11s rx %+9d B / %+7d pk   tx %+9d B / %+7d pk\n", \
               $1, $2-rb[$1], $3-rp[$1], $4-tb[$1], $5-tp[$1]
        seen[$1]=1 }
      else printf "  %-11s NEW interface\n", $1 }
    END { for (i=1; i<=n; i++) if (!(names[i] in seen)) printf "  %-11s GONE\n", names[i] }
  ' <(printf '%s\n' "$1") <(printf '%s\n' "$2")
}

show_counters() {
  w="${1:-$OM_WINDOW}"
  t0="$(counter_snap)"
  if [ -z "$t0" ]; then fail "cannot read /proc/net/dev"; return 1; fi
  if [ "$w" = "0" ]; then
    printf '%s\n' "$t0" | awk '{ printf "  %-11s rx %10d B / %8d pk   tx %10d B / %8d pk\n", $1, $2, $3, $4, $5 }'
    return 0
  fi
  sleep "$w"
  t1="$(counter_snap)"
  [ -n "$t1" ] || { fail "cannot read /proc/net/dev (second sample)"; return 1; }
  counter_delta "$t0" "$t1"
  ok "note: deltas include background traffic; airplane on = true zero-traffic baseline"
}

require_console() {
  if [ "$console_ok" != "1" ]; then
    die "subcommand '$SUB' needs the emulator console (adb emu), which is unreachable here. Run this on the emulator host; shell-side subcommands (status, interfaces, counters, wifi, airplane) work from anywhere adb reaches the device."
  fi
}

# --- subcommands -------------------------------------------------------------

cmd_status() {
  ok "status -- $SERIAL"
  echo "--- device ---"
  ok "  state: $STATE   sdk: $SDK (Android $REL)"
  echo "--- telephony (fake SIM) ---"
  ok "  sim.state: $(sim_state)   operator: $(sh_dev getprop gsm.operator.numeric) $(sh_dev getprop gsm.sim.operator.alpha)"
  ok "  data: reg=$(reg_state) conn=$(data_conn)   (conn: 0=DISCONNECTED 2=CONNECTED 3=SUSPENDED)"
  ok "  signal: $(nr_signal)"
  ok "  metered caps: $(mobile_caps)"
  if [ "$console_ok" = "1" ]; then
    emu_dev gsm status | sed 's/^/  gsm: /'
    emu_dev network status | sed 's/^/  net: /'
  else
    ok "  (console unavailable: data/voice/signal/meter/speed/delay states not readable; run on the emulator host for the full picture)"
  fi
  echo "--- agents ---"
  a="$(agents)"
  if [ -n "$a" ]; then printf '%s\n' "$a" | sed 's/^/  /'; else ok "  (none -- offline state)"; fi
  echo "--- wifi / airplane ---"
  ok "  wifi_on=$(wifi_flag)   airplane_mode_on=$(airplane_flag)"
  w="$(sh_dev cmd wifi status | grep -m1 'Wifi is' || true)"
  ok "  ${w:-(no wifi status line)}"
  echo "--- interfaces ---"
  sh_dev ip -br link | sed 's/^/  /'
  echo "  ipv4:"
  sh_dev ip -br addr | grep -E '/[0-9]+' | sed 's/^/  /'
  echo "  default routes (policy tables; MOBILE->eth0, WIFI->wlan0):"
  r="$(default_routes)"
  if [ -n "$r" ]; then printf '%s\n' "$r" | sed 's/^/    /'; else ok "    (none -- offline)"; fi
  echo "--- counters (window ${OM_WINDOW}s) ---"
  show_counters "$OM_WINDOW"
}

cmd_interfaces() {
  ok "interfaces -- $SERIAL"
  echo "--- ip -br link ---"
  sh_dev ip -br link | sed 's/^/  /'
  echo "--- ip -br addr (interfaces with IPv4) ---"
  sh_dev ip -br addr | grep -E '/[0-9]+' | sed 's/^/  /'
  echo "--- default routes ---"
  r="$(default_routes)"
  if [ -n "$r" ]; then printf '%s\n' "$r" | sed 's/^/  /'; else ok "  (none -- offline)"; fi
  ok "note: 'ip link show <dev>' is broken on this image (adb-level permission error); ip -br is the reliable form"
}

cmd_counters() {
  ok "counters -- $SERIAL (window ${1:-$OM_WINDOW}s)"
  show_counters "${1:-$OM_WINDOW}"
}

cmd_data() {
  st="${1:?usage: net_state.sh SERIAL data on|off|home|roaming|searching|denied|unregistered}"
  case "$st" in on|off|home|roaming|searching|denied|unregistered) ;; *) die "invalid data state: $st" ;; esac
  out="$(emu_dev gsm data "$st")"
  ok "gsm data $st -> $out"
  sleep 3
  ok "verify: gsm status:"; emu_dev gsm status | sed 's/^/  /'
  ok "verify: data reg=$(reg_state) conn=$(data_conn)"
  a="$(agents)"; [ -n "$a" ] && printf '%s\n' "$a" | sed 's/^/  /'
  ok "note: no netdev appears/disappears (slirp architecture: the emulated modem has no kernel interface); real traffic is unaffected unless airplane mode is used"
}

cmd_voice() {
  st="${1:?usage: net_state.sh SERIAL voice on|off|home|roaming|searching|denied|unregistered}"
  case "$st" in on|off|home|roaming|searching|denied|unregistered) ;; *) die "invalid voice state: $st" ;; esac
  out="$(emu_dev gsm voice "$st")"
  ok "gsm voice $st -> $out"
  sleep 2
  ok "verify:"; emu_dev gsm status | sed 's/^/  /'
}

cmd_signal() {
  r="${1:?usage: net_state.sh SERIAL signal RSSI [BER]  (RSSI 0..31 or 99, BER 0..7 or 99)}"
  b="${2:-0}"
  case "$r" in *[!0-9]*) die "RSSI must be numeric (0..31 or 99)" ;; esac
  case "$b" in *[!0-9]*) die "BER must be numeric (0..7 or 99)" ;; esac
  [ "$r" -le 99 ] || die "RSSI out of range: $r"
  [ "$b" -le 99 ] || die "BER out of range: $b"
  out="$(emu_dev gsm signal "$r" "$b")"
  ok "gsm signal $r $b -> $out"
  ok "applies on the next ~15 s update cycle; wait >=16 s before reading"
  ok "current reading (may be stale until the next cycle): $(nr_signal)"
  ok "note: rssi->ssRsrp is non-monotonic AND unstable: the same rssi=30 setting has been observed producing ssRsrp -59..-97 dBm (level 1..4) across reads -- never assert exact signal values in tests (see docs/NETWORK_QA.md)"
}

cmd_meter() {
  m="${1:?usage: net_state.sh SERIAL meter on|off}"
  case "$m" in on|off) ;; *) die "invalid meter state: $m (on|off)" ;; esac
  out="$(emu_dev gsm meter "$m")"
  ok "gsm meter $m -> $out"
  sleep 2
  c="$(mobile_caps)"
  ok "verify MOBILE caps: $c"
  case "$c" in
    *TEMPORARILY_NOT_METERED*) [ "$m" = "off" ] && ok "metered flag: UNMETERED (baseline)" || fail "metered flag still NOT_METERED after 'meter $m'" ;;
    *) [ "$m" = "on" ] && ok "metered flag: METERED" || fail "metered flag unexpectedly absent after 'meter $m'" ;;
  esac
}

cmd_speed() {
  p="${1:?usage: net_state.sh SERIAL speed gsm|hscsd|gprs|umts|edge|hsdpa|lte|evdo|5g|full|<kbps>|<up>:<down>}"
  case "$p" in
    gsm|hscsd|gprs|umts|edge|hsdpa|lte|evdo|5g|full) ;;
    *[0-9]*:*[0-9]*) ;;
    *[0-9]*) ;;
    *) die "invalid speed profile: $p" ;;
  esac
  out="$(emu_dev network speed "$p")"
  ok "network speed $p -> $out"
  ok "reported state now:"; emu_dev network status | sed 's/^/  /'
  ok "note: reported-state knob only -- NetworkAgent link bandwidth estimates do NOT change and real throughput is not shaped (see docs/NETWORK_QA.md)"
}

cmd_delay() {
  ms="${1:?usage: net_state.sh SERIAL delay MS}"
  case "$ms" in *[!0-9]*) die "delay must be numeric (ms)" ;; esac
  out="$(emu_dev network delay "$ms")"
  ok "network delay $ms -> $out"
  ok "reported state now:"; emu_dev network status | sed 's/^/  /'
  ok "note: REPORTED ONLY -- verified that real ping RTT is unchanged with delay set (see docs/NETWORK_QA.md)"
}

cmd_wifi() {
  w="${1:?usage: net_state.sh SERIAL wifi on|off}"
  case "$w" in
    on)  act=enable ;;
    off) act=disable ;;
    *) die "invalid wifi state: $w (on|off)" ;;
  esac
  sh_dev svc wifi "$act" >/dev/null
  sleep 5   # wifi enable: DHCP lease + NetworkAgent re-registration take a few s
  ok "svc wifi $act done"
  ok "verify: wifi_on=$(wifi_flag)"
  s="$(sh_dev cmd wifi status | grep -m1 'Wifi is' || true)"
  ok "verify: ${s:-(no wifi status line)}"
  a="$(agents)"; [ -n "$a" ] && printf '%s\n' "$a" | sed 's/^/  /'
  ok "note: wlan0 loses/regains its slirp DHCP lease; /proc/net/dev counters on wlan0 stop/start (see docs/NETWORK_QA.md)"
}

cmd_airplane() {
  a="${1:?usage: net_state.sh SERIAL airplane on|off}"
  case "$a" in
    on)  act=enable ;;
    off) act=disable ;;
    *) die "invalid airplane state: $a (on|off)" ;;
  esac
  sh_dev cmd connectivity airplane-mode "$act" >/dev/null
  sleep 5
  ok "cmd connectivity airplane-mode $act done"
  ok "verify: airplane_mode_on=$(airplane_flag)  wifi_on=$(wifi_flag)"
  ag="$(agents)"
  if [ -n "$ag" ]; then printf '%s\n' "$ag" | sed 's/^/  /'; else ok "  (no network agents)"; fi
  ok "interfaces:"; sh_dev ip -br addr | grep -E 'eth0|wlan0' | sed 's/^/  /'
  r="$(default_routes)"
  if [ -n "$r" ]; then printf '%s\n' "$r" | sed 's/^/  /'; else ok "  (no default routes)"; fi
  ok "note: airplane mode is the only state that really tears connectivity down (interfaces down, agents gone, traffic unreachable); gsm data off does NOT (slirp)"
}

cmd_restore() {
  ok "restore -- returning to observed device defaults (signal rssi $OM_SIGNAL_RSSI)"
  # airplane first: it force-disables wifi and tears everything down
  sh_dev cmd connectivity airplane-mode disable >/dev/null
  sleep 3
  sh_dev svc wifi enable >/dev/null
  sleep 5
  if [ "$console_ok" = "1" ]; then
    emu_dev gsm data home   | sed 's/^/  /'
    emu_dev gsm voice home  | sed 's/^/  /'
    emu_dev gsm meter off   | sed 's/^/  /'
    emu_dev gsm signal "$OM_SIGNAL_RSSI" 0 | sed 's/^/  /'
    emu_dev network speed full | sed 's/^/  /'
    emu_dev network delay 0    | sed 's/^/  /'
  else
    ok "console unavailable: skipping data/voice/meter/signal/speed/delay restore (run on the emulator host)"
  fi
  # let data re-registration + metered-flag propagation settle before the
  # final read (observed transients right after toggling: conn=3 SUSPENDED,
  # TEMPORARILY_NOT_METERED absent for a while)
  sleep 10
  echo "--- status after restore ---"
  cmd_status
}

# --- main ---------------------------------------------------------------------

STATE="$(adb_dev get-state 2>/dev/null || true)"
if [ "$STATE" != "device" ]; then
  die "device '$SERIAL' not online (get-state: ${STATE:-unreachable})"
fi
SDK="$(sh_dev getprop ro.build.version.sdk)"
REL="$(sh_dev getprop ro.build.version.release)"

console_ok=0
if "$OM_ADB" -s "$SERIAL" emu help >/dev/null 2>&1 </dev/null; then console_ok=1; fi

case "$SUB" in
  status)     cmd_status ;;
  interfaces) cmd_interfaces ;;
  counters)   cmd_counters "${1:-}" ;;
  data)       require_console; cmd_data "${1:-}" ;;
  voice)      require_console; cmd_voice "${1:-}" ;;
  signal)     require_console; cmd_signal "${1:-}" "${2:-}" ;;
  meter)      require_console; cmd_meter "${1:-}" ;;
  speed)      require_console; cmd_speed "${1:-}" ;;
  delay)      require_console; cmd_delay "${1:-}" ;;
  wifi)       cmd_wifi "${1:-}" ;;
  airplane)   cmd_airplane "${1:-}" ;;
  restore)    cmd_restore ;;
  *)          die "unknown subcommand: $SUB (see header for the list)" ;;
esac
verdict
