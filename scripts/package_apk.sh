#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Package installable APKs from built libopenmonitor.so files (aapt2
# pipeline, no Gradle — SPEC.md section 4.3 / Appendix B).
#
# Usage:
#   scripts/package_apk.sh [ABI ...]              per-ABI debug APKs
#                                                 (default: arm64-v8a x86_64)
#   scripts/package_apk.sh --universal [ABI ...]  ONE APK containing every
#                                                 listed ABI (default:
#                                                 arm64-v8a armeabi-v7a
#                                                 x86_64), named
#                                                 OpenMonitor-v<version>-universal.apk
#                                                 (SPEC.md section 8: the sole
#                                                 release asset, so Obtainium
#                                                 needs no APK picker).
#
# DEX STUB (SPEC.md section 4.3 platform note, verified 2026-12-19 on API 37):
# Android 17's PackageManager rejects APKs with no code path
# (INSTALL_FAILED_INVALID_APK: ... code is missing), even with valid native
# libs. Every APK therefore carries a minimal generated classes.dex — one
# empty marker class compiled with javac + d8 (~600 B). The dex is a BUILD
# ARTIFACT that never executes: all application logic remains 100% C++ in
# libopenmonitor.so (loaded by android.app.NativeActivity).
#
# ALIGNMENT — the final SIGNED apk must pass `zipalign -c 16` and keep 16 KB
# .so page alignment. Two hard-won details (empirically verified, see also
# docs/RELEASING.md):
#   * zipalign base alignment is 16 (not 4): stored resources.arsc and
#     classes.dex must be 16-byte aligned  ->  zipalign -f -P 16 16
#   * apksigner's default --alignment-preserved false repacks uncompressed
#     entries to 4-byte alignment and BREAKS the alignment; sign with
#     --alignment-preserved true, then re-assert zipalign -c 16 on the
#     signed output (post-sign assertions below + CI).
#
# Environment:
#   NDK               NDK root (same variable as scripts/build_android.sh,
#                     see docs/VERSIONS.md). Optional here; used for the
#                     16 KB-alignment self-check and as an android.jar
#                     candidate.
#   BUILD_TOOLS       Directory containing aapt2/zipalign/apksigner/d8/aapt.
#                     When unset, auto-detected (newest) from
#                     $ANDROID_HOME/build-tools or $HOME/Android/build-tools.
#   ANDROID_HOME      SDK root used for auto-detection of build-tools and
#                     the platform android.jar.
#   ANDROID_JAR       android.jar for `aapt2 link`. When unset, auto-detected
#                     from the NDK sysroot (older NDKs) or
#                     $ANDROID_HOME/platforms / $HOME/Android/platforms
#                     (newest). Note: NDK r30 no longer ships android.jar.
#   OM_KEYSTORE       Keystore path (default: $HOME/.android/debug-om.keystore,
#                     created with keytool on first run; deliberately OUTSIDE
#                     the repo). Release CI sets this to the decoded release
#                     key (.github/workflows/release.yml, docs/RELEASING.md);
#                     an explicitly set OM_KEYSTORE is never auto-created.
#   OM_KEYSTORE_PASS  Keystore/key password.
#   OM_KEYSTORE_ALIAS Key alias (default: androiddebugkey).
#
# Output:
#   per-ABI mode:   build/apk/openmonitor-debug-<ABI>.apk
#   universal mode: build/apk/OpenMonitor-v<version>-universal.apk
set -euo pipefail

cd "$(dirname "$0")/.."
REPO="$PWD"
BUILD="$REPO/build"
APK_OUT="$BUILD/apk"

UNIVERSAL=0
ARGS=()
for arg in "$@"; do
  case "$arg" in
    --universal) UNIVERSAL=1 ;;
    *) ARGS+=("$arg") ;;
  esac
done
ABIS=("${ARGS[@]+"${ARGS[@]}"}")
if [ "${#ABIS[@]}" -eq 0 ]; then
  if [ "$UNIVERSAL" -eq 1 ]; then
    ABIS=(arm64-v8a armeabi-v7a x86_64) # SPEC.md section 8 universal release set
  else
    ABIS=(arm64-v8a x86_64)
  fi
fi

die() { echo "package_apk: $*" >&2; exit 1; }

# --- locate build-tools (aapt2, zipalign, apksigner, d8, aapt) --------------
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

# --- llvm-strip (NDK): strip debug info from the .so that goes INTO the apk --
# RelWithDebInfo debug info (.symtab/.debug_*) dominates the APK size (~32 MB
# per ABI unstripped -> ~7 MB stripped). The build tree keeps the unstripped
# .so for debugging; only the staging copy is stripped (see build_apk). Like
# the objdump alignment check below, this is optional — without NDK we ship
# unstripped and warn.
STRIP=""
if [ -n "${NDK:-}" ]; then
  STRIP="$(ls -1 "$NDK"/toolchains/llvm/prebuilt/*/bin/llvm-strip 2>/dev/null | head -1 || true)"
fi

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
  if [ -n "${OM_KEYSTORE:-}" ]; then
    die "OM_KEYSTORE=$KEYSTORE does not exist; an explicitly provided keystore is never auto-created (release keys must be stable, SPEC.md section 8)"
  fi
  echo "package_apk: creating debug keystore $KEYSTORE"
  mkdir -p "$(dirname "$KEYSTORE")"
  keytool -genkeypair \
    -keystore "$KEYSTORE" \
    -storepass "$KS_PASS" -keypass "$KS_PASS" \
    -alias "$KS_ALIAS" \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi

# --- version (universal APK name; SPEC.md section 8: tag == versionName) ----
OM_VERSION="$(sed -n 's/.*android:versionName="\([^"]*\)".*/\1/p' app/AndroidManifest.xml | head -1)"
if [ -z "$OM_VERSION" ]; then
  OM_VERSION="$(sed -n 's/^project(OpenMonitor VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt | head -1)"
fi

# --- classes.dex stub (Android 17+ requires a code path; see header) ---------
command -v javac >/dev/null 2>&1 || die "javac not found on PATH (a JDK is required for the classes.dex stub; see docs/RELEASING.md)"
D8="$BUILD_TOOLS/d8"
[ -x "$D8" ] || die "$BUILD_TOOLS/d8 not found (build-tools required for the dex stub)"
DEX_DIR="$BUILD/dex-stub"
rm -rf "$DEX_DIR"
mkdir -p "$DEX_DIR/src/org/openmonitor" "$DEX_DIR/classes"
cat > "$DEX_DIR/src/org/openmonitor/BuildArtifactMarker.java" <<'JAVA_EOF'
// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Empty marker class - build artifact only, never executed. Android 17
// (API 37) PackageManager rejects APKs with no code path (SPEC.md section
// 4.3 platform note); this stub satisfies that requirement while all
// application logic remains 100% C++ in libopenmonitor.so.
package org.openmonitor;
public final class BuildArtifactMarker {
    private BuildArtifactMarker() { }
}
JAVA_EOF
javac -encoding UTF-8 -d "$DEX_DIR/classes" "$DEX_DIR/src/org/openmonitor/BuildArtifactMarker.java"
"$D8" --release --min-api 26 --output "$DEX_DIR" \
  "$DEX_DIR/classes/org/openmonitor/BuildArtifactMarker.class"
DEX="$DEX_DIR/classes.dex"
[ -f "$DEX" ] || die "d8 did not produce classes.dex"

# --- resources (ABI-independent) ----------------------------------------------
mkdir -p "$APK_OUT"
RES_ZIP="$BUILD/res.zip"
"$AAPT2" compile --dir app/res -o "$RES_ZIP"

# --- packaging: one function builds ONE apk from N ABIs -----------------------
# usage: build_apk <output.apk> <abi> [<abi> ...]
build_apk() {
  local OUT="$1"; shift
  local TAG BASE ALIGNED STAGE ABI SO OBJDUMP
  TAG="$(basename "$OUT" .apk)"
  BASE="$APK_OUT/.base-${TAG}.apk"
  ALIGNED="$APK_OUT/.aligned-${TAG}.apk"
  STAGE="$APK_OUT/.stage-${TAG}"

  # 1. base APK: manifest + compiled resources (SPEC.md Appendix B step 2)
  "$AAPT2" link -o "$BASE" --manifest app/AndroidManifest.xml -I "$ANDROID_JAR" "$RES_ZIP"

  # 2. dex stub + every ABI's native lib, stored UNCOMPRESSED so zipalign
  #    can page-align them (SPEC.md Appendix B step 3)
  rm -rf "$STAGE"
  mkdir -p "$STAGE"
  cp "$DEX" "$STAGE/classes.dex"
  local LIBS=()
  for ABI in "$@"; do
    SO="$BUILD/android-${ABI}/app/libopenmonitor.so"
    [ -f "$SO" ] || die "build/android-${ABI}/app/libopenmonitor.so missing — run scripts/build_android.sh ${ABI} first"
    mkdir -p "$STAGE/lib/${ABI}"
    # Ship a STRIPPED .so: --strip-unneeded drops .symtab/.debug_* (the bulk of
    # a RelWithDebInfo build) but keeps .dynsym, so the runtime still resolves
    # android_main. Stripping the staging copy leaves the build tree unstripped
    # for debugging (the objdump check below reads it); strip never changes
    # LOAD-segment alignment, and install+run on the emulator is the real proof.
    cp "$SO" "$STAGE/lib/${ABI}/libopenmonitor.so"
    if [ -n "$STRIP" ]; then
      "$STRIP" --strip-unneeded "$STAGE/lib/${ABI}/libopenmonitor.so"
    else
      echo "package_apk: WARNING: llvm-strip not found (set NDK); shipping UNSTRIPPED ${ABI} .so" >&2
    fi
    LIBS+=("lib/${ABI}/libopenmonitor.so")
  done
  (cd "$STAGE" && zip -q -0 -X "$BASE" classes.dex "${LIBS[@]}")
  rm -rf "$STAGE"

  # 3. alignment: -P 16 => .so entries on 16 KB pages; base 16 => stored
  #    resources.arsc / classes.dex 16-byte aligned (see header notes).
  "$ZIPALIGN" -f -P 16 16 "$BASE" "$ALIGNED"

  # 4. sign. --alignment-preserved true is MANDATORY: apksigner's default
  #    repacks uncompressed entries to 4-byte alignment and breaks step 3.
  rm -f "$OUT" "$OUT.idsig"
  "$APKSIGNER" sign --alignment-preserved true \
    --ks "$KEYSTORE" \
    --ks-pass "pass:${KS_PASS}" \
    --key-pass "pass:${KS_PASS}" \
    --ks-key-alias "$KS_ALIAS" \
    --out "$OUT" "$ALIGNED"
  "$APKSIGNER" verify "$OUT"

  # 5. post-sign assertions (SPEC.md section 4.3): the FINAL signed apk must
  #    pass zipalign -c 16 and keep 16 KB .so page alignment.
  "$ZIPALIGN" -c 16 "$OUT" >/dev/null || die "$OUT: post-sign 'zipalign -c 16' FAILED"
  "$ZIPALIGN" -c -P 16 16 "$OUT" >/dev/null || die "$OUT: post-sign 16 KB .so page alignment FAILED"

  # 6. ELF-level sanity: every shipped .so has 16 KB (2**14) LOAD alignment
  #    (NDK r28+ default for 64-bit; forced for 32-bit in build_android.sh).
  if [ -n "${NDK:-}" ]; then
    OBJDUMP="$(ls -1 "$NDK"/toolchains/llvm/prebuilt/*/bin/llvm-objdump 2>/dev/null | head -1 || true)"
    if [ -n "$OBJDUMP" ]; then
      for ABI in "$@"; do
        "$OBJDUMP" -p "$BUILD/android-${ABI}/app/libopenmonitor.so" |
          awk '/LOAD/ { n++; if ($NF != "2**14") bad=1 } END { exit (n && !bad) ? 0 : 1 }' ||
          die "libopenmonitor.so (${ABI}): LOAD segments are not 16 KB (2**14) aligned"
      done
    fi
  fi

  rm -f "$BASE" "$ALIGNED"
  echo "package_apk: wrote $OUT"
}

# --- mode dispatch -------------------------------------------------------------
if [ "$UNIVERSAL" -eq 1 ]; then
  [ -n "$OM_VERSION" ] || die "could not determine version (manifest versionName / CMake project version)"
  build_apk "$APK_OUT/OpenMonitor-v${OM_VERSION}-universal.apk" "${ABIS[@]}"
else
  for ABI in "${ABIS[@]}"; do
    build_apk "$APK_OUT/openmonitor-debug-${ABI}.apk" "$ABI"
  done
fi
