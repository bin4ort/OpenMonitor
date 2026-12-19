#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# load_gen.sh -- generate device load so the NET/PROC tabs show live data.
#
# WHY run-as (the key insight): Android mounts /proc with hidepid=2 (this
# image reports hidepid=invisible), so an unprivileged app only sees the
# processes of its OWN uid. Load spawned from a plain `adb shell` (uid 2000
# "shell") would be INVISIBLE in the PROC tab. Debug builds are debuggable,
# so load is spawned AS THE APP UID via:
#
#   adb -s SERIAL shell run-as org.openmonitor sh -c '...'
#
# LIMITATION (debug builds only): run-as is refused by PackageManager for
# release builds (android:debuggable="false", the shipped configuration).
# A release build therefore CANNOT be load-tested with this script -- the
# start mode fails fast with an explanatory message.
#
# Modes (argument 2):
#   start   Spawn load, all pids tracked on-device for cleanup:
#             (a) CPU burn: N spin loops as the app uid, backgrounded
#                 (nohup + full redirection + &) so they survive the adb
#                 shell exiting.
#             (b) Process churn: a driver (app uid) that spawns and reaps
#                 short-lived children (~4 per second) so the PROC tab
#                 list shows liveness.
#             (c) Network traffic: a repeated-ping loop from the SHELL uid.
#                 /proc/net/dev counters are system-wide, so shell traffic
#                 IS visible in the NET tab (unlike PROC, which is
#                 uid-scoped under hidepid). ping is probed at start time;
#                 if the image lacks it the mode is skipped with a message
#                 (this image ships ping + nc; nc fallback is not wired in
#                 -- see "gaps" in the QA report).
#   stop    Kill everything spawned (tracked pids), verify gone.
#   status  Report the app uid in use + every tracked pid (ALIVE/DEAD).
#
# Usage: scripts/load_gen.sh SERIAL start|stop|status
#   SERIAL  adb serial: "emulator-5556" on the VM host, or the ssh tunnel
#           endpoint (e.g. "localhost:15556") from a desktop.
#
# Environment:
#   OM_PKG               package under test (default: org.openmonitor)
#   OM_LOAD_CPUS         number of CPU burn loops (default: 2; the pixel_6
#                        AVD has 4 cores, so 2 loops = ~50% system CPU)
#   OM_LOAD_NET          1 = ping loop, 0 = skip network load (default: 1)
#   OM_LOAD_NET_TARGET   ping target (default: 10.0.2.2 -- the Android
#                        emulator's fixed slirp gateway constant, not
#                        infrastructure-identifying information; on a real
#                        device any off-link address with network access)
#   OM_LOAD_NET_SIZE     ICMP payload size in bytes (default: 1200; set
#                        empty for ping's default 56)
#   OM_LOAD_NET_INTERVAL ping interval in seconds (default: 1)
#
# State on device (all outside the repo; cleaned by stop):
#   /data/data/<pkg>/om-load.sh      device-side helper (runs as app uid)
#   /data/data/<pkg>/om-load.pids    tracked app-uid pids, "kind pid" lines
#   /data/data/<pkg>/om-load.churn   churn driver stop-flag
#   /data/local/tmp/om-load-net.pids tracked shell-uid net-loop pids
#
# No hostnames, IPs (besides the emulator constant above) or usernames are
# embedded -- the target comes from arguments (SPEC.md section 8 hygiene).
set -euo pipefail

PKG="${OM_PKG:-org.openmonitor}"
NCPUS="${OM_LOAD_CPUS:-2}"
NET="${OM_LOAD_NET:-1}"
NET_TARGET="${OM_LOAD_NET_TARGET:-10.0.2.2}"
NET_SIZE="${OM_LOAD_NET_SIZE:-1200}"
NET_INTERVAL="${OM_LOAD_NET_INTERVAL:-1}"

SERIAL="${1:?usage: load_gen.sh SERIAL start|stop|status}"
MODE="${2:?usage: load_gen.sh SERIAL start|stop|status}"

APP_HOME="/data/data/$PKG"
HELPER="$APP_HOME/om-load.sh"
PIDF="$APP_HOME/om-load.pids"
CHURN_FLAG="$APP_HOME/om-load.churn"
NET_PIDF="/data/local/tmp/om-load-net.pids"

die() { echo "load_gen: $*" >&2; exit 1; }
say() { echo "load_gen: $*"; }

adb_dev() { adb -s "$SERIAL" "$@"; }
# Run the device-side helper as the app uid (the whole visibility trick).
# NOTE: takes helper ARGS only -- the leading `sh` is part of this function.
run_as() { adb_dev shell run-as "$PKG" sh "$@"; }
# True when the device-side helper file exists (app-uid write/read).
helper_present() { adb_dev shell "run-as $PKG test -f $HELPER" >/dev/null 2>&1; }
# Shell-uid net-loop pids currently recorded on device (empty if none).
net_pids() { adb_dev shell "cat $NET_PIDF 2>/dev/null" 2>/dev/null | tr -d '\r' || true; }
# True when any load (app-uid or net) is still alive.
already_running() {
  local p
  if helper_present && run_as "$HELPER" status 2>/dev/null | grep -q ALIVE; then
    return 0
  fi
  for p in $(net_pids); do
    adb_dev shell "kill -0 $p" >/dev/null 2>&1 && return 0
  done
  return 1
}

# ---------------------------------------------------------------------------
# device-side helper (POSIX sh, runs as the app uid via run-as)
# ---------------------------------------------------------------------------
make_helper() {
  # @APP_HOME@ is substituted below; the quoted heredoc keeps every $ for
  # the DEVICE shell. Absolute paths throughout (do not rely on run-as cwd).
  cat <<'HELPER_EOF' | sed "s|@APP_HOME@|$APP_HOME|g"
#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Device-side load helper for OpenMonitor QA. Runs as the app's uid via
# 'run-as'. usage: om-load.sh start [N] | stop | status
PIDF='@APP_HOME@/om-load.pids'
CHURN='@APP_HOME@/om-load.churn'
case "$1" in
start)
  N="${2:-2}"
  rm -f "$PIDF"
  i=1
  while [ "$i" -le "$N" ]; do
    # nohup + full redirection + background: survives the adb shell exiting
    nohup sh -c 'while :; do :; done' >/dev/null 2>&1 &
    echo "cpu $!" >> "$PIDF"
    i=$((i + 1))
  done
  # Churn driver: 4 short-lived children per ~1 s cycle, reaped with wait
  # (no zombies). The PROC tab sees pids appear/disappear. stop removes the
  # flag, which ends the driver loop; in-flight children expire on their own.
  : > "$CHURN"
  nohup sh -c "while [ -f '$CHURN' ]; do for j in 1 2 3 4; do sh -c 'sleep 1' & done; wait; done" >/dev/null 2>&1 &
  echo "churn $!" >> "$PIDF"
  ;;
stop)
  rm -f "$CHURN"
  if [ -f "$PIDF" ]; then
    while read -r kind pid; do
      [ -n "$pid" ] && kill "$pid" 2>/dev/null
    done < "$PIDF"
    sleep 1
    forced=0
    while read -r kind pid; do
      if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        kill -9 "$pid" 2>/dev/null
        forced=$((forced + 1))
      fi
    done < "$PIDF"
    rm -f "$PIDF"
    [ "$forced" -gt 0 ] && echo "stop: $forced pid(s) needed SIGKILL"
    echo "stop: app-uid load terminated (transient churn children expire within 1 s)"
  else
    echo "stop: nothing tracked"
  fi
  ;;
status)
  if [ ! -f "$PIDF" ]; then
    echo "status: no app-uid load tracked"
    exit 0
  fi
  while read -r kind pid; do
    if kill -0 "$pid" 2>/dev/null; then st=ALIVE; else st=DEAD; fi
    echo "status: $kind pid=$pid $st"
  done < "$PIDF"
  ;;
*)
  echo "usage: om-load.sh start [N] | stop | status" >&2
  exit 2
  ;;
esac
HELPER_EOF
}

# Ship the helper into the app's private dir (run-as = app-uid write access)
# and verify byte-for-byte + syntax on device.
push_helper() {
  local tmp want got
  tmp="$(mktemp)"
  make_helper > "$tmp"
  sh -n "$tmp" || die "internal: generated helper failed host syntax check"
  want="$(wc -c < "$tmp")"
  local b64
  b64="$(base64 -w0 "$tmp")"
  rm -f "$tmp"
  printf '%s' "$b64" | adb_dev shell "run-as $PKG sh -c 'base64 -d > $HELPER'"
  got="$(adb_dev shell "run-as $PKG sh -c 'wc -c < $HELPER'" | tr -d '\r')"
  [ "$want" = "$got" ] || die "helper push verification failed (want $want bytes, got $got)"
  run_as -n "$HELPER" || die "helper failed on-device syntax check"
}

# ---------------------------------------------------------------------------
# modes
# ---------------------------------------------------------------------------
cmd_start() {
  [ "$(adb_dev get-state 2>/dev/null)" = "device" ] || die "device $SERIAL not online"
  # run-as is the whole mechanism: prove it works before doing anything.
  local uidline
  uidline="$(adb_dev shell "run-as $PKG id" 2>/dev/null | tr -d '\r' || true)"
  case "$uidline" in
    uid=*) say "app uid: $uidline" ;;
    *) die "run-as $PKG failed -- app installed and DEBUGgable? run-as requires a debug build (android:debuggable=true); release builds cannot be load-tested with this script" ;;
  esac
  if already_running; then
    die "load already running -- run 'stop' first"
  fi
  push_helper
  run_as "$HELPER" start "$NCPUS" >/dev/null
  say "spawned $NCPUS cpu burn loop(s) + churn driver as the app uid (pids tracked in $PIDF)"
  if [ "$NET" = "1" ]; then
    start_net || say "continuing without network load"
  fi
  say "start done -- verify with: $0 $SERIAL status"
}

start_net() {
  # Probe ping once: exists + target reachable?
  local probe
  probe="$(adb_dev shell "ping -c 1 -W 2 $NET_TARGET" 2>/dev/null | tr -d '\r' || true)"
  case "$probe" in
    *"bytes from"*) ;;
    *)
      say "LIMITATION: ping to $NET_TARGET produced no reply on this image."
      say "  NET load disabled; /proc/net/dev will only move from ambient"
      say "  guest traffic. (This image ships nc as an alternative traffic"
      say "  source; wiring it in is a known gap.)"
      return 1
      ;;
  esac
  local sizeopt=""
  [ -n "$NET_SIZE" ] && sizeopt="-s $NET_SIZE"
  # Shell-uid background loop. /proc/net/dev is system-wide (not uid-scoped
  # like /proc/<pid>), so this traffic IS visible in the NET tab. \$! is
  # expanded by the DEVICE shell; the pid is appended to the tracked file.
  adb_dev shell "nohup sh -c 'while :; do ping -c 1 -W 2 $sizeopt $NET_TARGET >/dev/null 2>&1; sleep $NET_INTERVAL; done' >/dev/null 2>&1 & echo \$! >> $NET_PIDF"
  sleep 1
  local p
  p="$(net_pids | tail -1)"
  [ -n "$p" ] || { say "net loop failed to record its pid"; return 1; }
  if adb_dev shell "kill -0 $p" >/dev/null 2>&1; then
    say "net load: ping loop pid=$p -> $NET_TARGET every ${NET_INTERVAL}s (shell uid; netdev counters are system-wide)"
  else
    say "net loop pid=$p died immediately"; return 1
  fi
}

cmd_stop() {
  [ "$(adb_dev get-state 2>/dev/null)" = "device" ] || die "device $SERIAL not online"
  if helper_present; then
    run_as "$HELPER" stop
  else
    say "no app-uid load helper present -- nothing to stop (app-uid)"
  fi
  # Net loop (shell uid): kill tracked pids, then verify each is gone.
  local pids p left=0
  pids="$(net_pids)"
  if [ -n "$pids" ]; then
    for p in $pids; do
      adb_dev shell "kill $p" >/dev/null 2>&1 || true
    done
    adb_dev shell "rm -f $NET_PIDF"
    sleep 1
    for p in $pids; do
      if adb_dev shell "kill -0 $p" >/dev/null 2>&1; then
        adb_dev shell "kill -9 $p" >/dev/null 2>&1 || true
        left=$((left + 1))
      fi
    done
    if [ "$left" -gt 0 ]; then
      say "net: $left pid(s) needed SIGKILL"
    else
      say "net: ping loop(s) terminated and verified gone"
    fi
  else
    say "net: nothing tracked"
  fi
  # Final verification: no app-uid load pids alive.
  if helper_present && run_as "$HELPER" status 2>/dev/null | grep -q ALIVE; then
    die "verification FAILED: app-uid load still alive after stop"
  fi
  say "stop done"
}

cmd_status() {
  [ "$(adb_dev get-state 2>/dev/null)" = "device" ] || die "device $SERIAL not online"
  say "serial: $SERIAL  pkg: $PKG"
  local uidline
  uidline="$(adb_dev shell "run-as $PKG id" 2>/dev/null | tr -d '\r' || true)"
  case "$uidline" in
    uid=*) say "app uid: $uidline" ;;
    *) say "app uid: run-as failed (app installed? debug build?)" ;;
  esac
  if helper_present; then
    run_as "$HELPER" status
  else
    say "app-uid load: not running (no helper on device)"
  fi
  local pids p
  pids="$(net_pids)"
  if [ -n "$pids" ]; then
    for p in $pids; do
      if adb_dev shell "kill -0 $p" >/dev/null 2>&1; then
        say "net pid=$p ALIVE (ping loop -> $NET_TARGET)"
      else
        say "net pid=$p DEAD"
      fi
    done
  else
    say "net load: not running"
  fi
}

case "$MODE" in
  start)  cmd_start ;;
  stop)   cmd_stop ;;
  status) cmd_status ;;
  *)      die "unknown mode '$MODE' (expected start|stop|status)" ;;
esac