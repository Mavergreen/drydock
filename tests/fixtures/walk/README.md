# Walker fixtures

`make.sh` writes every fixture here except `electron-asar-4.3.4.asar` and the `*.expected` files.

It also writes `tests/fixtures/verdict/`'s `app-links.zip`, `parity.zip` and `jni.jar`, zipping the trees `tests/lib/verdict-trees.sh` builds with clang22; `verdict_loads` builds the parity tree again and checks `parity.zip` still holds it.
And it writes `misaligned-chain.dylib`, a chained-fixups dylib whose two rebases sit at 4 mod 8, so the sanitized sweep (`verdict_asan`) lowers a chain no 8-byte load may assume aligned.

`fat.macho` holds `tests/fixture.macho` twice, as its x86_64 and arm64 slices: the walker names a slice by its fat entry, not its contents.

Each `NAME.expected` is `drydock-verdict --walk`'s output for one input of `tests/verdict_walk_test.sh`, written by the tool once and then checked by hand against the input's known contents.

`electron-asar-4.3.4.asar` was written by the real tool, so the walker is tested against its output:

- tool: `@electron/asar` 4.3.4, under node 24.24.0
- command: `asar pack src app.asar --unpack '*.node'`
- input `src/`: `a.js` (6 bytes), `dir/b.txt` (100 bytes), `dir/l` a symlink to `a.js`, and `native.node` (4 bytes, unpacked)
- sha256: `e086d484ae3c4d5e9984e299b801675467ac0dfb6119c2c1c75d8003be39f0bd` (902 bytes)

The tool recorded `dir/l`'s target root-relative, as `dir/a.js`.
`walk_test` builds the unpacked `native.node` beside it at run time.
