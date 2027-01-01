#!/bin/bash
# Builds the runtime with devkitPro's MSYS shell:
#   C:\Modding\3ds\devkitPro\msys2\usr\bin\bash.exe -l <path to this file> [make arguments]
cd "$(dirname "$0")" || exit 1
PUG=${PUG_DIR:-../../PugRpgRuntime}
[ -f "$PUG/tools/build.sh" ] || { echo "PugRpgRuntime is missing at $PUG. In RpgPug: git submodule update --init --recursive"; exit 1; }
. "$PUG/tools/build.sh"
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
build "$@"
