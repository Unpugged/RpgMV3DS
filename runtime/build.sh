#!/bin/bash
# Builds the runtime with devkitPro's MSYS shell:
#   C:\Modding\3ds\devkitPro\msys2\usr\bin\bash.exe -l <path to this file> [make arguments]
# DEVKITPRO is set to the install's real location (its MSYS /opt/devkitpro mount may be stale).
export DEVKITPRO=/c/Modding/3ds/devkitPro
export DEVKITARM=$DEVKITPRO/devkitARM
cd "$(dirname "$0")" || exit 1
# Stamp the runtime with its git commit; main.c is touched so line 1 of the log is never stale.
# (QuickJS's applied local patch doesn't count as dirty.)
RUNTIME_GIT=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
git -c core.autocrlf=true diff --quiet --ignore-submodules=dirty HEAD 2>/dev/null || RUNTIME_GIT="$RUNTIME_GIT-dirty"
# ...and with the commit of the code it shares with the other engine (PugRpgRuntime).
PUG=${PUG_DIR:-../../PugRpgRuntime}
RUNTIME_GIT="$RUNTIME_GIT+shared-$(git -C "$PUG" rev-parse --short HEAD 2>/dev/null || echo unknown)"
[ -z "$(git -C "$PUG" status --porcelain 2>/dev/null)" ] || RUNTIME_GIT="$RUNTIME_GIT-dirty"
export RUNTIME_GIT
touch source/main.c
# Local QuickJS changes (third_party/PATCHES.md): apply them to a fresh checkout. The patch has LF
# line endings, so the checkout must too (git's autocrlf would give it CRLF on Windows).
if [ "$(git -C third_party/quickjs config core.autocrlf)" != "false" ]; then
    git -C third_party/quickjs config core.autocrlf false
    git -C third_party/quickjs checkout -- .
    echo "QuickJS checked out again with LF line endings"
fi
if ! git -C third_party/quickjs apply --reverse --check ../quickjs-local.patch 2>/dev/null; then
    git -C third_party/quickjs apply ../quickjs-local.patch || { echo "quickjs-local.patch doesn't apply"; exit 1; }
    echo "Applied quickjs-local.patch"
fi
make "$@" 2>&1 | grep -v -E '^\s+\||^\s+\^|^\s*[0-9]+ \|'
exit "${PIPESTATUS[0]}"
