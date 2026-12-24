# JavaFX 25 on 10.9: jdk-25's evidence of 2026-12-13

jdk-25 made these files on 2026-12-13, when it first ran JavaFX 25.0.5.1's upstream Mac natives on Mac OS X 10.9
through drydock scripts and a stand-in library. They were copied into Drydock on 2026-12-21 and are kept here
verbatim, comments and host paths included. They are the whole evidence set: no later one replaces them, and
binary-backports' `on-mavericks-javafx` job proves the same thing on every release of its `javafx-25` recipe.

- `scripts/*.dd`: the drydock scripts, one a native. Each redirects to the stand-in at the path it had on jdk-25's
  host; binary-backports' recipe (`../javafx-25/`) redirects to Recaulk instead.
- `stand-in/bbstandin.m`, `spikeshim.m`, `chkstk.s`: the stand-in library's sources, for what the natives import
  that 10.9 lacks. `HelloFX.java` is the program that ran.

The natives are not committed. They are members of
`javafx-graphics-25.0.5.1-mac.jar`, which `tests/data/verdict-inputs.tsv` pins and `verdict_javafx_test.sh`
fetches by digest. Each native's SHA-256, measured on the copies of 2026-12-21 with `shasum -a 256`; all but
`libprism_mtl.dylib` equal the `member` digests of `../javafx-25/set.recipe`, which declines `libprism_mtl.dylib`:

| native | SHA-256 |
| --- | --- |
| `libdecora_sse.dylib` | `f532927762fd667151aeb1dc2f3581fddeb0360b7e492353a12cf5fdff8a63be` |
| `libglass.dylib` | `e28aaaabdae8f7dbf2c64d180877f45eab6e714d1d9df5753d243aef690312bc` |
| `libjavafx_font.dylib` | `ab277ea20b94361548fd4824c035cc4c83b405338f4150f8e880e6f55550da43` |
| `libjavafx_iio.dylib` | `b009a9c81cac1cb3a0b93373efd79e5d6314310f356ddc3de09d374ccd190a6c` |
| `libprism_common.dylib` | `6bf3145b90cc65ebb6801b1bf3a407f0bc4236f1bd9aa24e97032cbc8f535e49` |
| `libprism_es2.dylib` | `9ff4f879af02c9aeff17e43726d3aac26f79ddd7f421e89557283a985632fb23` |
| `libprism_mtl.dylib` | `2fd8975faef74d83e8de132caf9c40c4f0e2e6aa79e87e8e4ace72436cf6fa5a` |
| `libprism_sw.dylib` | `a99f027f2240cb9cc4ed6763820da38cffc02d087ce6b07dd09e4d986d5b87bc` |
