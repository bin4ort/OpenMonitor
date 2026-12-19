#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Package an installable debug APK from built libopenmonitor.so files
# (aapt2 pipeline, no Gradle — SPEC.md section 4.3 / Appendix B).
#
# Usage: scripts/package_apk.sh [ABI ...]     (default: arm64-v8a x86_64)
#
# Environment:
#   NDK               NDK root (same variable as scripts/build_android.sh,
#                     see docs/VERSIONS.md). Optional here; used for the
#                     16 KB-alignment self-check and as an android.jar
#                     candidate.
#   BUILD_TOOLS       Directory containing aapt2/zipalign/apksigner. When
#                     unset, auto-detected (newest) from $ANDROID_HOME/build-tools
#                     or $HOME/Android/build-tools.
#   ANDROID_HOME      SDK root used for auto-detection of build-tools and
#                     the platform android.jar.
#   ANDROID_JAR       android.jar for `aapt2 link`. When unset, auto-detected
#                     from the NDK sysroot (older NDKs) or
#                     $ANDROID_HOME/platforms / $HOME/Android/platforms
#                     (newest). Note: NDK r30 no longer ships android.jar.
#   OM_KEYSTORE       Debug keystore path
#                     (default: $HOME/.android/debug-om.keystore — created
#                     with keytool on first run; deliberately OUTSIDE the repo).
#   OM_KEYSTORE_PASS  Keystore/key password (default: "android" — the public
#                     AOSP debug-keystore convention, not a secret).
#   OM_KEYSTORE_ALIAS Key alias (default: androiddebugkey).
#
# Output: build/apk/openmonitor-debug-<ABI>.apk for each ABI.
set -euo pipefail

cd "$(dirname "$0")/.."
REPO="$PWD"
BUILD="$REPO/build"
APK_OUT="$BUILD/apk"

ABIS=("$@")
if [ "${#ABIS[@]}" -eq 0 ]; then
  ABIS=(arm64-v8a x86_64)
fi

die() { echo "package_apk: $*" >&2; exit 1; }

# --- locate build-tools (aapt2, zipalign, apksigner, aapt) ------------------
if [ -z "${BUILD_TOOLS:-}" ]; then
  for root in "${ANDROID_HOME:-}" "$HOME/Android"; do
    [ -n "$root" ] || continue
    cand="$(ls -1d "$root"/build-tools/*/ 2>/dev/null | sort -V | tail -1 || true)"
    [ -n "$cand" ] && BUILD_TOOLS="${cand%/}" && break
  done
fi
[ -n "${BUILD_TOOLS:-}" ] || die "build-tools not found; set BUILD_TOOLS or ANDROID_HOME"
[ -x "$BUILD_TOOLS/aapt2" ] || die "$BUILD_TOOLS does not contain aapt2"
AAPT2="$BUILD_TOOLS/aapt2"
ZIPALIGN="$BUILD_TOOLS/zipalign"
APKSIGNER="$BUILD_TOOLS/apksigner"
[ -x "$ZIPALIGN" ] || die "$BUILD_TOOLS does not contain zipalign"
[ -x "$APKSIGNER" ] || die "$BUILD_TOOLS does not contain apksigner"

# --- locate android.jar for aapt2 link ---------------------------------------
if [ -z "${ANDROID_JAR:-}" ]; then
  # Older NDKs ship android.jar in the sysroot (SPEC.md Appendix B path);
  # NDK r30 no longer does, so fall back to an SDK platform below.
  if [ -n "${NDK:-}" ]; then
    ANDROID_JAR="$(ls -1 "$NDK"/toolchains/llvm/prebuilt/*/sysroot/usr/lib/android-*/android.jar 2>/dev/null | sort -V | tail -1 || true)"
  fi
fi
if [ -z "${ANDROID_JAR:-}" ]; then
  for root in "${ANDROID_HOME:-}" "$HOME/Android"; do
    [ -n "$root" ] || continue
    cand="$(ls -1d "$root"/platforms/android-*/ 2>/dev/null | sort -V | tail -1 || true)"
    if [ -n "$cand" ] && [ -f "${cand%/}/android.jar" ]; then
      ANDROID_JAR="${cand%/}/android.jar"
      break
    fi
  done
fi
[ -n "${ANDROID_JAR:-}" ] && [ -f "$ANDROID_JAR" ] || die "android.jar not found; set ANDROID_JAR or install an SDK platform"

# --- debug keystore (user-level, never inside the repo) ----------------------
DEFAULT_KS_DIR="$HOME/.android"
if [ -n "${OM_KEYSTORE:-}" ]; then
  KEYSTORE="$OM_KEYSTORE"
else
  KEYSTORE="$DEFAULT_KS_DIR/debug-om.keystore"
fi
if [ -n "${OM_KEYSTORE_PASS:-}" ]; then
  KS_PASS="$OM_KEYSTORE_PASS"
else
  KS_PASS="android"
fi
KS_ALIAS="${OM_KEYSTORE_ALIAS:-androiddebugkey}"
if [ ! -f "$KEYSTORE" ]; then
  echo "package_apk: creating debug keystore $KEYSTORE"
  mkdir -p "$(dirname "$KEYSTORE")"
  keytool -genkeypair \
    -keystore "$KEYSTORE" \
    -storepass "$KS_PASS" -keypass "$KS_PASS" \
    -alias "$KS_ALIAS" \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi

# --- resources (ABI-independent) ----------------------------------------------
mkdir -p "$APK_OUT"
RES_ZIP="$BUILD/res.zip"
"$AAPT2" compile --dir app/res -o "$RES_ZIP"

# --- per-ABI pipeline ----------------------------------------------------------
for ABI in "${ABIS[@]}"; do
  SO="$BUILD/android-${ABI}/app/libopenmonitor.so"
  [ -f "$SO" ] || die "build/android-${ABI}/app/libopenmonitor.so missing — run scripts/build_android.sh ${ABI} first"

  BASE="$APK_OUT/base-${ABI}.apk"
  ALIGNED="$APK_OUT/aligned-${ABI}.apk"
  OUT="$APK_OUT/openmonitor-debug-${ABI}.apk"

  # 1. base APK: manifest + compiled resources (SPEC.md Appendix B step 2)
  "$AAPT2" link -o "$BASE" --manifest app/AndroidManifest.xml -I "$ANDROID_JAR" "$RES_ZIP"

  # 2. native lib, stored UNCOMPRESSED so zipalign can page-align it
  STAGE="$BUILD/apk-stage-${ABI}"
  rm -rf "$STAGE"
  mkdir -p "$STAGE/lib/${ABI}"
  cp "$SO" "$STAGE/lib/${ABI}/libopenmonitor.so"
  (cd "$STAGE" && zip -q -0 -X "$BASE" "lib/${ABI}/libopenmonitor.so")
  rm -rf "$STAGE"

  # 3. 16 KB page alignment. NOTE: build-tools' zipalign expresses the .so
  #    page size via -P <kb>; -p is fixed at 4 KB and cannot combine with -P,
  #    so "zipalign -p 16" from SPEC.md Appendix B is realized here as
  #    -P 16 with a 4-byte base alignment for the remaining entries.
  "$ZIPALIGN" -f -P 16 4 "$BASE" "$ALIGNED"
  "$ZIPALIGN" -c -P 16 4 "$ALIGNED" >/dev/null

  # 4. sign with the user-level debug keystore
  rm -f "$OUT"
  "$APKSIGNER" sign \
    --ks "$KEYSTORE" \
    --ks-pass "pass:${KS_PASS}" \
    --key-pass "pass:${KS_PASS}" \
    --ks-key-alias "$KS_ALIAS" \
    --out "$OUT" "$ALIGNED"
  "$APKSIGNER" verify "$OUT"

  # 5. sanity: the ELF itself must have 16 KB (2**14) LOAD alignment
  #    (NDK r28+ default; SPEC.md section 3 / section 9).
  if [ -n "${NDK:-}" ]; then
    OBJDUMP="$(ls -1 "$NDK"/toolchains/llvm/prebuilt/*/bin/llvm-objdump 2>/dev/null | head -1 || true)"
    if [ -n "$OBJDUMP" ]; then
      "$OBJDUMP" -p "$SO" |
        awk '/LOAD/ { n++; if ($NF != "2**14") bad=1 } END { exit (n && !bad) ? 0 : 1 }' ||
        die "$SO: LOAD segments are not 16 KB (2**14) aligned"
    fi
  fi

  rm -f "$BASE" "$ALIGNED"
  echo "package_apk: wrote $OUT"
done