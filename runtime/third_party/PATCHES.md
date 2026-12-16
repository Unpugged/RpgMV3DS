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
