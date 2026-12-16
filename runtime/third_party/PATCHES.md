# Local changes to third-party code

Never commit inside a submodule. Local changes to QuickJS-ng live in `quickjs-local.patch`, which
`build.sh` applies to `quickjs/` when it isn't applied yet.

By hand, from `third_party/quickjs/`:

    git apply ../quickjs-local.patch            # apply
    git apply --reverse ../quickjs-local.patch  # undo

After changing QuickJS again, regenerate the patch from `third_party/quickjs/` and commit it:

    git diff > ../quickjs-local.patch

## quickjs-local.patch

- **Legacy RegExp statics** (`RegExp.$1`-`$9`, `lastMatch`/`$&`, `input`/`$_`, `leftContext`/`` $` ``,
  `rightContext`/`$'`, `lastParen`/`$+`). Every browser keeps them, and RPG Maker plugins (Yanfly's
  among them) read notetags through `RegExp.$1` after `line.match(...)`. QuickJS doesn't have them.
  The last successful `RegExp.prototype.exec` (which `match`, `replace`, `test` go through) is
  remembered in the `JSContext`.
- **Byte loads for unaligned reads on ARM** (`cutils.h`: `get_u32`, `get_i32`, `put_u32`, `get_u16`,
  `get_i16`, `put_u16`). QuickJS reads bytecode operands and atom tables through these at any address.
  Built with `-mno-unaligned-access`, GCC turned their `memcpy` into calls; without it, into unaligned
  word loads and stores, which Azahar gets wrong where they cross a page (the atom table got corrupted
  and boot hung in `JS_FreeAtomStruct`). Inline byte loads are correct everywhere and nearly as fast
  (method-call benchmark: 893 ms against 1027 with the calls and 867 with unaligned loads).
