#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# qa_tabs.sh -- install/launch smoke QA for OpenMonitor (v1).
#
# Steps: adb install -r, logcat -c, am start the NativeActivity, wait ~3 s,
# screencap -> capture.png, dump logcat, scan for crash markers
# (FATAL EXCEPTION / fatal signals / AndroidRuntime), print a verdict.
# Exit 0 on PASS, non-zero on FAIL.
#
# LIMITATION (v1 scope): per-tab navigation is NOT automated. Tapping a tab
# needs on-screen coordinates, which the parent supplies at assembly time;
# the flow then extends as:
#   adb -s SERIAL shell input tap X Y   (select tab)
#   <wait>                               (let the tab render/collect)
#   adb -s SERIAL exec-out screencap -p > capture-<tab>.png
# v1 therefore covers: default-tab capture + crash check.
#
# Usage: scripts/qa_tabs.sh SERIAL [APK]
#   SERIAL  adb serial: "emulator-5556" on the VM host, or the ssh tunnel
#           endpoint (e.g. "localhost:15556") from a desktop.
#   APK     APK to install. Default: the NEWEST APK under build/apk/ that
#           this clone produces (scripts/package_apk.sh output:
#           openmonitor-debug-<ABI>.apk / OpenMonitor-v<ver>-universal.apk,
#           built from scripts/build_android.sh outputs).
#
# Environment:
#   OM_QA_OUT    output directory for capture.png + qa-logcat.txt
#                (default: ./qa-out)
#   OM_QA_WAIT   seconds to wait after launch before capturing (default: 3)
#   OM_ACTIVITY  activity to start (default:
#                org.openmonitor/android.app.NativeActivity)
#
# No hostnames, IPs or usernames are embedded (SPEC.md section 8 hygiene).
set -uo pipefail   # NOT -e: run every check so the verdict is complete

SERIAL="${1:?usage: qa_tabs.sh SERIAL [APK]}"
APK="${2:-}"
OUT_DIR="${OM_QA_OUT:-$PWD/qa-out}"
WAIT_SECS="${OM_QA_WAIT:-3}"
ACTIVITY="${OM_ACTIVITY:-org.openmonitor/android.app.NativeActivity}"
PKG="${ACTIVITY%%/*}"

REPO="$(cd "$(dirname "$0")/.." && pwd)"

failures=0
fail() { echo "qa_tabs: FAIL: $*" >&2; failures=$((failures + 1)); }
ok()   { echo "qa_tabs: $*"; }

# --- 0. resolve the APK -----------------------------------------------------
if [ -z "$APK" ]; then
  APK="$(ls -t "$REPO"/build/apk/*.apk 2>/dev/null | head -1 || true)"
  if [ -z "$APK" ]; then
    fail "no APK found under $REPO/build/apk/ -- run scripts/build_android.sh <ABI> then scripts/package_apk.sh <ABI> first (or pass an APK path)"
    echo "qa_tabs: VERDICT: FAIL (no APK)" >&2
    exit 1
  fi
  ok "apk (auto, newest in build/apk): $APK"
fi
[ -f "$APK" ] || { fail "APK not found: $APK"; echo "qa_tabs: VERDICT: FAIL (apk missing)" >&2; exit 1; }
APK_SIZE="$(wc -c < "$APK")"

adb_dev() { adb -s "$SERIAL" "$@"; }

# --- 1. device online -------------------------------------------------------
STATE="$(adb_dev get-state 2>/dev/null || true)"
if [ "$STATE" != "device" ]; then
  fail "device '$SERIAL' not online (get-state: ${STATE:-unreachable})"
  echo "qa_tabs: VERDICT: FAIL (device offline)" >&2
  exit 1
fi
ok "device: $SERIAL online"

# --- 2. install -------------------------------------------------------------
INSTALL_OUT="$(adb_dev install -r "$APK" 2>&1)" || true
case "$INSTALL_OUT" in
  *Success*) ok "install: Success (install -r)" ;;
  *)
    fail "install failed: $INSTALL_OUT"
    case "$INSTALL_OUT" in
      *INSTALL_FAILED_UPDATE_INCOMPATIBLE*|*signatures*)
        fail "hint: signature mismatch -- 'adb -s $SERIAL uninstall $PKG' first (debug vs release certs cannot update in place)" ;;
    esac
    ;;
esac

# --- 3. clear logcat --------------------------------------------------------
adb_dev logcat -c >/dev/null 2>&1 || fail "logcat -c failed"

# --- 4. launch --------------------------------------------------------------
LAUNCH_OUT="$(adb_dev shell am start -W -n "$ACTIVITY" 2>&1)" || true
case "$LAUNCH_OUT" in
  *"Status: ok"*) ok "launch: $ACTIVITY started (am start -W)" ;;
  *) fail "launch problem: $LAUNCH_OUT" ;;
esac

# --- 5. settle + capture ----------------------------------------------------
sleep "$WAIT_SECS"
mkdir -p "$OUT_DIR" || fail "cannot create output dir $OUT_DIR"
CAPTURE="$OUT_DIR/capture.png"
adb_dev exec-out screencap -p > "$CAPTURE" 2>/dev/null
CAP_SIZE=0
[ -f "$CAPTURE" ] && CAP_SIZE="$(wc -c < "$CAPTURE")"
if [ "$CAP_SIZE" -lt 1024 ]; then
  fail "screencap produced only $CAP_SIZE bytes (expected a real PNG)"
else
  MAGIC="$(head -c 8 "$CAPTURE" | od -An -tx1 | tr -d ' \n')"
  if [ "$MAGIC" != "89504e470d0a1a0a" ]; then
    fail "capture.png is not a PNG (bad magic: $MAGIC)"
  else
    ok "capture: $CAPTURE ($CAP_SIZE bytes, PNG ok)"
  fi
fi

# --- 6. logcat dump + crash scan --------------------------------------------
LOGCAT="$OUT_DIR/qa-logcat.txt"
adb_dev logcat -d > "$LOGCAT" 2>/dev/null || fail "logcat -d failed"
LC_LINES=0
[ -f "$LOGCAT" ] && LC_LINES="$(wc -l < "$LOGCAT")"

CRASH_PAT='FATAL EXCEPTION|Fatal signal|SIGSEGV|SIGABRT|SIGBUS|E/AndroidRuntime|ANR in '"$PKG"
HITS="$(grep -cE "$CRASH_PAT" "$LOGCAT" 2>/dev/null || true)"
[ -n "$HITS" ] || HITS=0
if [ "$HITS" -gt 0 ]; then
  fail "$HITS crash-marker line(s) in logcat:"
  grep -E "$CRASH_PAT" "$LOGCAT" | head -5 | sed 's/^/qa_tabs:   /' >&2
else
  ok "logcat: $LC_LINES lines, 0 crash markers (pattern: FATAL EXCEPTION / fatal signal / SIGSEGV / SIGABRT / SIGBUS / E/AndroidRuntime / ANR)"
fi

# --- 7. process alive -------------------------------------------------------
PID="$(adb_dev shell "pidof $PKG" 2>/dev/null | tr -d '\r' | awk '{print $1}' || true)"
if [ -z "$PID" ]; then
  # pidof fallback: ps scan (process name = package name for this app)
  PID="$(adb_dev shell "ps -A -o PID,NAME" 2>/dev/null | tr -d '\r' | awk -v p="$PKG" '$2 == p { print $1; exit }' || true)"
fi
if [ -n "$PID" ]; then
  ok "process: $PKG alive (pid $PID) after ${WAIT_SECS}s"
else
  fail "$PKG not running after launch (crashed or never started)"
fi

# --- 8. verdict -------------------------------------------------------------
echo "qa_tabs: --- summary -------------------------------------------"
echo "qa_tabs:   serial:   $SERIAL"
echo "qa_tabs:   apk:      $APK ($APK_SIZE bytes)"
echo "qa_tabs:   capture:  $CAPTURE"
echo "qa_tabs:   logcat:   $LOGCAT ($LC_LINES lines)"
echo "qa_tabs:   note:     v1 = default-tab capture + crash check; per-tab taps need coordinates (parent supplies at assembly time)"
if [ "$failures" -eq 0 ]; then
  echo "qa_tabs: VERDICT: PASS"
  exit 0
else
  echo "qa_tabs: VERDICT: FAIL ($failures failure(s))" >&2
  exit 1
fi