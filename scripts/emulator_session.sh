#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# emulator_session.sh - interactive session helpers for the emulator fleet.
#
# Ensures the adb-over-ssh tunnel for a TARGET is up (delegating to
# tunnel_emulator.sh), then offers shell / logcat / screencap / scrcpy
# subcommands against the connected device. All session artifacts (logcat
# captures, screenshots) land in a timestamped file under a session log
# directory so nothing is lost between iterations.
#
# Commit hygiene (SPEC.md section 8): no hostnames, IPs or aliases are
# recorded here - the ssh target comes from the SSH_HOST environment
# variable, exactly like tunnel_emulator.sh.
#
# Usage:
#   SSH_HOST=<your-vm> scripts/emulator_session.sh TARGET <sub> [args]
#
#   TARGET   openmonitor | openmonitor-2 | coreqa-4 | coreqa-6 | coreqa-8
#            | coreqa-12   (mirrors the table in tunnel_emulator.sh - keep
#            both in sync when the fleet changes)
#
#   Subcommands:
#     open                ensure tunnel + adb connect (idempotent); print serial
#     status              adb device state + boot props for TARGET
#     shell               interactive adb shell on TARGET
#     logcat [filter...]  stream logcat in the foreground, tee'd to
#                         <logdir>/logcat-<TARGET>-<timestamp>.log (ctrl-c stops)
#     logcat-bg [filter]  start a persistent detached logcat capture writing to
#                         the same timestamped file layout; prints pid + path
#     logcat-stop         stop the background capture for TARGET (if any)
#     screencap [out.png] one-shot screenshot via `adb exec-out screencap -p`;
#                         default path <logdir>/shot-<TARGET>-<timestamp>.png
#     screenloop [secs]   background screenshot loop (the scrcpy-free visual
#                         fallback): writes <logdir>/loop-<TARGET>-<ts>-%04d.png
#                         every N seconds (default 5); stop with screenloop-stop
#     screenloop-stop     stop the background screenshot loop for TARGET
#     scrcpy              run scrcpy -s <serial> if installed; otherwise print
#                         install instructions and point at screenloop
#
#   Environment:
#     SSH_HOST            ssh target hosting the emulators (required for the
#                         tunnel; not needed if the tunnel is already up)
#     OM_SESSION_LOGDIR   session artifact directory
#                         (default: $HOME/.local/state/om-sessions)
#
# Notes:
#   - `adb emu` console commands do NOT work over the tunnel; run them on the
#     VM host itself (docs/EMULATOR_ENV.md).
#   - scrcpy rides on top of adb, so once the tunnel is up
#     `scrcpy -s localhost:<local-port>` works from the desktop; scrcpy is not
#     installed by default there (see the `scrcpy` subcommand for install
#     hints and the screenloop fallback).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

SSH_HOST="${SSH_HOST:-localhost}"
LOGDIR="${OM_SESSION_LOGDIR:-$HOME/.local/state/om-sessions}"

usage() {
  cat >&2 <<EOF
Usage: SSH_HOST=<your-vm> scripts/emulator_session.sh TARGET <sub> [args]

TARGET: openmonitor | openmonitor-2 | coreqa-4 | coreqa-6 | coreqa-8 | coreqa-12

Subcommands:
  open                ensure tunnel + adb connect (idempotent); print serial
  status              adb device state + boot props for TARGET
  shell               interactive adb shell on TARGET
  logcat [filter...]  foreground logcat, tee'd to <logdir>/logcat-TARGET-<ts>.log
  logcat-bg [filter]  persistent detached logcat capture (same file layout)
  logcat-stop         stop the background logcat capture for TARGET
  screencap [out.png] one-shot screenshot (default <logdir>/shot-TARGET-<ts>.png)
  screenloop [secs]   background screenshot loop every N s (default 5)
  screenloop-stop     stop the background screenshot loop for TARGET
  scrcpy              scrcpy -s <serial>, or install hints + fallback

Env: SSH_HOST (ssh target), OM_SESSION_LOGDIR (default
\$HOME/.local/state/om-sessions). See the file header for full notes.
EOF
  exit 2
}

[ $# -ge 2 ] || usage
TARGET="$1"; shift
SUB="$1"; shift || true

# TARGET -> local tunnel port (mirror of scripts/tunnel_emulator.sh).
case "$TARGET" in
  openmonitor)   local_port=15555 ;;
  openmonitor-2) local_port=15556 ;;
  coreqa-4)      local_port=15557 ;;
  coreqa-6)      local_port=15558 ;;
  coreqa-8)      local_port=15559 ;;
  coreqa-12)     local_port=15560 ;;
  *)
    echo "session: unknown TARGET '$TARGET'" >&2
    echo "         valid: openmonitor openmonitor-2 coreqa-4 coreqa-6 coreqa-8 coreqa-12" >&2
    exit 2
    ;;
esac

SERIAL="localhost:${local_port}"

command -v adb >/dev/null 2>&1 || {
  echo "session: adb not found on PATH (install platform-tools)" >&2
  exit 3
}

stamp() { date +%Y%m%d-%H%M%S; }

device_up() {
  # True when the tunneled device is connected AND booted.
  adb -s "$SERIAL" get-state >/dev/null 2>&1 || return 1
  [ "$(adb -s "$SERIAL" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = "1" ]
}

ensure_tunnel() {
  if device_up; then
    echo "session: $TARGET already connected at $SERIAL"
    return 0
  fi
  echo "session: opening tunnel $SERIAL -> ${SSH_HOST}:localhost:<adb-port> for '$TARGET'"
  SSH_HOST="$SSH_HOST" "${SCRIPT_DIR}/tunnel_emulator.sh" "$TARGET" >/dev/null
  # Give adb a moment to register the connection, then wait for boot.
  for _ in $(seq 1 30); do
    device_up && { echo "session: $TARGET ready at $SERIAL"; return 0; }
    sleep 2
  done
  echo "session: $TARGET not reachable at $SERIAL after 60 s" >&2
  echo "         check the emulator is running on ${SSH_HOST} (vm list / vm <group> status)" >&2
  return 1
}

pidfile() { echo "${LOGDIR}/.$TARGET.$1.pid"; }

case "$SUB" in
  open)
    ensure_tunnel
    ;;
  status)
    ensure_tunnel
    echo "serial:   $SERIAL"
    echo "state:    $(adb -s "$SERIAL" get-state 2>/dev/null || echo unreachable)"
    adb -s "$SERIAL" shell sh -c 'echo "sdk:      $(getprop ro.build.version.sdk)"; echo "release:  $(getprop ro.build.version.release)"; echo "nproc:     $(nproc)"' 2>/dev/null || true
    ;;
  shell)
    ensure_tunnel
    exec adb -s "$SERIAL" shell
    ;;
  logcat)
    ensure_tunnel
    mkdir -p "$LOGDIR"
    out="${LOGDIR}/logcat-${TARGET}-$(stamp).log"
    echo "session: logcat tee -> $out (ctrl-c to stop)"
    adb -s "$SERIAL" logcat "$@" 2>&1 | tee "$out"
    ;;
  logcat-bg)
    ensure_tunnel
    mkdir -p "$LOGDIR"
    pf="$(pidfile logcat)"
    if [ -f "$pf" ] && kill -0 "$(cat "$pf")" 2>/dev/null; then
      echo "session: logcat capture already running (pid $(cat "$pf"))"
      exit 0
    fi
    out="${LOGDIR}/logcat-${TARGET}-$(stamp).log"
    setsid nohup adb -s "$SERIAL" logcat "$@" >>"$out" 2>&1 </dev/null &
    echo $! >"$pf"
    echo "session: persistent logcat capture started"
    echo "  pid:  $(cat "$pf")"
    echo "  file: $out"
    echo "  stop: scripts/emulator_session.sh $TARGET logcat-stop"
    ;;
  logcat-stop)
    pf="$(pidfile logcat)"
    if [ -f "$pf" ]; then
      kill "$(cat "$pf")" 2>/dev/null || true
      rm -f "$pf"
      echo "session: logcat capture stopped"
    else
      echo "session: no logcat capture recorded for $TARGET"
    fi
    ;;
  screencap)
    ensure_tunnel
    mkdir -p "$LOGDIR"
    out="${1:-${LOGDIR}/shot-${TARGET}-$(stamp).png}"
    adb -s "$SERIAL" exec-out screencap -p >"$out"
    echo "session: screenshot -> $out ($(wc -c <"$out") bytes)"
    ;;
  screenloop)
    ensure_tunnel
    mkdir -p "$LOGDIR"
    pf="$(pidfile screenloop)"
    if [ -f "$pf" ] && kill -0 "$(cat "$pf")" 2>/dev/null; then
      echo "session: screenloop already running (pid $(cat "$pf"))"
      exit 0
    fi
    interval="${1:-5}"
    prefix="${LOGDIR}/loop-${TARGET}-$(stamp)"
    setsid nohup bash -c "while :; do adb -s '$SERIAL' exec-out screencap -p > '${prefix}-%04d.png' 2>/dev/null; sleep '$interval'; done" </dev/null >/dev/null 2>&1 &
    echo $! >"$pf"
    echo "session: screenshot loop started (every ${interval}s)"
    echo "  pid:   $(cat "$pf")"
    echo "  files: ${prefix}-NNNN.png"
    echo "  stop:  scripts/emulator_session.sh $TARGET screenloop-stop"
    ;;
  screenloop-stop)
    pf="$(pidfile screenloop)"
    if [ -f "$pf" ]; then
      pkill -P "$(cat "$pf")" 2>/dev/null || true
      kill "$(cat "$pf")" 2>/dev/null || true
      rm -f "$pf"
      echo "session: screenloop stopped"
    else
      echo "session: no screenloop recorded for $TARGET"
    fi
    ;;
  scrcpy)
    ensure_tunnel
    if command -v scrcpy >/dev/null 2>&1; then
      exec scrcpy -s "$SERIAL" "$@"
    fi
    cat >&2 <<EOF
session: scrcpy is not installed on this desktop.

Install it (any one of):
  Debian/Ubuntu:  sudo apt install scrcpy
  Fedora:         sudo dnf install scrcpy
  Arch:           sudo pacman -S scrcpy
  macOS:          brew install scrcpy
  Or from source: https://github.com/Genymobile/scrcpy (needs adb + libsdl2)

scrcpy rides on adb, so the existing tunnel is enough - after installing:
  scripts/emulator_session.sh $TARGET scrcpy
(equivalent to: scrcpy -s $SERIAL)

No scrcpy yet? Use the screenshot fallback instead:
  scripts/emulator_session.sh $TARGET screenloop    # periodic PNGs
  scripts/emulator_session.sh $TARGET screencap     # one-shot PNG
EOF
    exit 4
    ;;
  *)
    usage
    ;;
esac