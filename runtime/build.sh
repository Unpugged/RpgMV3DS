#!/bin/bash
# Builds the runtime with devkitPro's MSYS shell:
#   C:\Modding\3ds\devkitPro\msys2\usr\bin\bash.exe -l <path to this file> [make arguments]
# DEVKITPRO is set to the install's real location (its MSYS /opt/devkitpro mount may be stale).
export DEVKITPRO=/c/Modding/3ds/devkitPro
export DEVKITARM=$DEVKITPRO/devkitARM
cd "$(dirname "$0")" || exit 1
# Stamp the runtime with its git commit; main.c is touched so line 1 of the log is never stale.
export RUNTIME_GIT=$(git describe --always --dirty 2>/dev/null || echo unknown)
touch source/main.c
make "$@" 2>&1 | grep -v -E '^\s+\||^\s+\^|^\s*[0-9]+ \|'
exit "${PIPESTATUS[0]}"
