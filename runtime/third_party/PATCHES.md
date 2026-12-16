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
- **Regexp flags without the getter** (`quickjs.c`: `js_regexp_flags_string`). `match`, `replace` and
  `split` read a regexp's `flags`, and the built-in getter reads eight more properties by name. For a
  plain RegExp (only `lastIndex` of its own, `RegExp.prototype` as prototype, the built-in getter
  still there) the string is built from the compiled flags; any other object reads the property.
  `JS_RegExpExec` also calls the built-in `exec` directly. `str.match(re)`: 36.5 -> 18.9 us in Azahar.
- **First-character skip in `lre_exec`** (`libregexp.c`). A pattern that starts with a character
  (`char`/`char_i` after the search loop, not sticky, not a surrogate-pair string) starts matching at
  the first position holding that character, with the matcher's own case folding, and fails at once
  when there is none. Checked against the same patterns with the skip off on 2289 cases.
  `re.exec` on a short string without the character: 15 -> 6 us.
- **Short integer strings to numbers** (`quickjs.c`: `JS_ToNumberHintFree`). An 8-bit string of up to
  9 decimal digits, or `0x` with up to 7 hex digits, converts directly (exact in an int32) instead of
  through a C string and the full-precision parser. Obfuscated plugins index their name tables with
  `'0x1f' - 0` on every property access: 1.8 us now.

Line endings: the patch is LF, so `build.sh` checks QuickJS out with `core.autocrlf=false`. A
checkout from before that (CRLF files) makes `git diff` rewrite whole files: convert them to LF first.
