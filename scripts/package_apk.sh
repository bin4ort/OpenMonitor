#!/usr/bin/env bash
# Package an installable debug APK from built .so files (aapt2 pipeline, no Gradle).
# Pipeline per SPEC.md Appendix B: aapt2 compile/link -> zip lib/<abi>/ ->
# zipalign -p 16 -> apksigner (user-level debug keystore, never in repo).
set -euo pipefail
echo "TODO(toolchain): implement aapt2 packaging pipeline (SPEC.md Appendix B)" >&2
exit 1
