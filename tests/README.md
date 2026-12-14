# tests

The suites are the `add_test` entries in `../CMakeLists.txt`, all run by `ctest`
(and so by shipyard's `run-repo-tests.sh`). While iterating, `shipyard-ctest --preset x86_64-quick` (or `arm64-quick`)
leaves out the tests labelled `slow` (`scripts/slow-label-hint.sh BUILD_DIR` names any other that has grown past two minutes);
the full `x86_64` preset runs before a push. `objc_reference_set` and `objc_reference_rebuild` SKIP with "inputs
unchanged since the pass at ..." when nothing they read (`tests/objc/lib/reference_inputs.sh` lists it) changed
since they passed in that build tree; `DRYDOCK_OBJC_FORCE=1` runs them anyway. Not every one has a row here yet:

| test | what it proves |
|---|---|
| `family_conventions` | shipyard's `check-family-conventions.sh`, the gate CI's conventions workflow runs (shell portability among it), against the installed shipyard rather than CI's `@v1`. Needs a git checkout and `python3` with PyYAML, and fails without either rather than skipping; CI's release job provisions PyYAML |
| `jansson_pin_test` | `scripts/pin-jansson.sh`, the pins bot's Jansson step, against a `file://` codeload tree and a scratch git upstream: it writes only the `SHA256=` line of `components/jansson/version`, only from a tarball whose tree equals the pinned commit's `git archive`, and `fill` answers only when `REF` or `DIGEST` moved and `SHA256` is stale. SKIPs (77) without git |
| `linux_glibc_floor_test` | `packaging/elf-needs.sh` on the built `drydock-macho-rewrite`, `drydock-objc`, `drydock-resources` and `drydock-xcode`: none asks for a glibc above the floor `tests/linux_archive_test.sh` states, so a build that binds a newer symbol (Jansson's `_GNU_SOURCE` bound `__isoc23_strtoll@GLIBC_2.38`) fails before a release packages it. Bites only where the host's glibc is newer than the floor, as on every CI Linux runner; not registered on macOS; SKIPs (77) on a Linux host whose glibc is no newer than the floor |
| `linux_pin_test` | `scripts/pin-linux-clang.sh`, which `.github/workflows/pins-bot.yml` runs on a Renovate branch, against a `file://` release and a scratch git repo: it writes `components/objc-receipt-clang/linux-sha256` only from an archive it verified against the release's `SHA256SUMS`, only for the version the checkout pins, and `fill` answers only when that version moved and the digest is stale. SKIPs (77) without git |
| `objc_*` (`tests/objc/`) | the Objective-C analyzer's suites, host-agnostic: each builds its fixtures with the pinned clang22 and runs `drydock-objc` on them, here and on Linux (`.github/workflows/release.yml`'s Linux job). `objc_cli` also asserts the split is honest: on every host (a Mac labels them too, and modern-smoke runs that label alone), `ctest -L macos-only` lists no `objc_` entry but a `_macos` half and the maintainer-gated `objc_reference_set`, `objc_reference_rebuild`, `objc_iterm2_acceptance` and `objc_attest_codex`, naming any other |
| `objc_sdk_inventory`, `objc_sdk_signatures` | only `scripts/objc-sdk-inventory.sh`'s argument checks (usage, exit 2, no output), which run before it needs a compiler, so on every host |
| `objc_report_parity` | reports are byte-identical on every host: ten fixtures, one or more per analyzer suite, committed under `parity/` as built on 10.9 by the pinned clang22 (so reports are compared on identical inputs whatever host compiler is installed), each analyzed in inventory mode against `reference/objc` under the pinned id `drydock-objc-parity`, give the reports whose sha256 `parity/digests.tsv` holds. One, `body`, is a verified provider closing sends through its source receipt: archived, declared, linked through `link-args`, with build evidence, its prefix, evidence and receipt committed beside it. Where clang22 can be fetched, the test also rebuilds the fixtures from `fixtures/` and prints a NOTE (never a failure) naming the committed files the compiler there no longer reproduces. A mismatch names the fixture and both digests; to regenerate, rebuild on 10.9 with `lib/objc_parity_build.sh`, commit the objects, then regenerate a `digests.tsv` row only in a commit that says what changed in the report |
| `objc_line_order` | of several line-table rows at one address, the last one emitted governs it on every host, whatever order this host's `qsort` leaves equal keys in: 120 rows at three addresses in a scrambled order, through `objc_sort_lines` and `objc_line_at` (`objc-lines-driver`) |
| `objc_gh_acceptance` | the first real binary: gh `2.105.0-mavericks.5`'s `bin/gh`, fetched with `fetch_product_pkg.sh` and verified against the release's `SHA256SUMS`, analyzed in strict mode as `objc-compat.sh` would: exit 0, zero sends, and one report sha256 on every host. Needs `cpio` on Linux; SKIPs (77) only when github.com cannot be reached |
| `objc_sdk_inventory_macos`, `objc_sdk_signatures_macos` | the other half of each: the wrapper builds a Mach-O libclang reader with the pinned clang22 and runs it over real SDK headers, which only a Mac can execute. macOS-only, skipped on Linux with its reason |
| `grow_test` | hermetic: the grow, every base-relative re-baser, `mg_verify`, `mg_plausible`, against synthetic images. `test_raise_holds_two_images_at_most` bounds a raise's memory only where realloc grows the image in place; on macOS 26 realloc moves it, so the test reports INFO and skips the bound (observed: peak +256 MB, resident +16 MB after the raise; the cause of that extra transient peak is not yet found, since realloc alone and realloc plus shifting the image both measured 0 MB there; on 10.9 the same raise peaks at +144 MB for a 128 MB image, snapshot plus bit mask, with resident +16 MB after and the image not moved) |
| `guard_page_test` | hermetic: a load command shorter than its kind's struct, last in an image that ends against a `PROT_NONE` page, so a reader that takes a field past the command faults on any host (CI included), not only under libgmalloc. For an 8-byte command of each kind some reader takes fields from (`LC_SEGMENT_64`, `LC_SYMTAB`, `LC_FUNCTION_STARTS`, `LC_DYLD_EXPORTS_TRIE` and 18 more), on the raise route and the lowering, the grow must refuse, saying the image fails validation, and every reader of a whole image (`mg_rebases_read`, `mg_find_trie`, the walkers, the oracles, `mhr_scan`, `mlo_file_verdict` and the rest) must refuse it without a fault. Every reader of a load command's name (`mo_lc_str_at`, `mo_map_build`, `mimp_report`) must refuse an `LC_RPATH`, `LC_LOAD_DYLIB` or `LC_ID_DYLIB` whose name has no NUL before the command ends, and read one whose NUL is its last byte; a positive control reads the byte past the image and must fault, or the test skips |
| `grown_binary_runs_test` | runs what a header grow produced: a PIE executable linked with `-headerpad 0`, and `/usr/bin/printf` where it qualifies, each grown by more `LC_RPATH`s than its pad holds, then run beside its input with the same arguments and environment -- stdout, stderr and exit status must agree. Structure checks cannot see a wrong entry point: with `LC_MAIN`'s `entryoff` left unbumped the grown binary still passes `verify`, and dies here of SIGBUS |
| `image_test` | walks `tests/fixture.macho`, a real 10.9-built executable, against `src/image.c`'s reader — exercised against a binary a linker actually emitted, not one this test invented. And `mi_wrap`'s floor: a command of each of the 27 kinds a reader here casts to its struct is refused when shorter than that struct (restated from `<mach-o/loader.h>`, not taken from `src/image.c`'s table), and accepted at its length |
| `trie_test` | hermetic: `src/trie.c`'s export-trie rebuild (decode, shift, re-serialize) against hand-built and hand-computed trie byte buffers — no fixture file needed, same reasoning as `grow_test` |
| `linkedit_test` | hermetic: `src/linkedit.c`'s `ml_bump_all` (the `__LINKEDIT` offset-bump table) against a synthetic image built by hand via `mi_wrap` — no fixture file needed, same reasoning as `trie_test` |
| `script_test` | hermetic: `src/script.c`'s edit-script tokenizer and parser against hand-written script text — the quoting shapes `compat/translate.sh`'s `mt_quote` emits, the statement table, the directives, and parse errors reported by line. Run with `MallocScribble=1` so its use-after-free regression test actually fails if the bug returns |
| `uuid_test` | hermetic: `src/uuid.c`'s stamp against values computed outside it (Python's `hashlib` over the same input), its version bytes, re-stamping, and which UUIDs `info` may call stamped |
| `edit_test` | hermetic: `src/edit.c`'s execution model against a synthetic image written to a temp directory — statements apply in order and each sees the last one's result, the result lands in `OUT` with the input's mode, a refusal part-way leaves the input byte-for-byte and inode-for-inode untouched with no `OUT` or temp file created, an `OUT` that is the input is refused before anything is read, the final verify ignores `MACHO_NO_VERIFY`, and only a thin 64-bit Mach-O is accepted |
| `change_dylib_test` | builds real dylibs, rewrites a real executable, and **runs it** — a wrong library ordinal shows up as a dyld failure, not a silent mis-binding. Also covers `src/fat.c`'s fat-arch validation (both read-side, via `fix_macho`, and write-side) and the install path's symlink / hard-link / ordinary-file handling as a caller of `change_dylib` sees it (a symlinked FILE updates its target and keeps the link; a hard-linked one is refused rather than split). It is also where **the repo's two fat loops are compared**: `src/rewrite.c`'s `mr_process_fat` and `src/edit.c`'s `me_run_fat` get the same operation over the same corpus of hand-built containers, and must return the same exit code and the same OUT byte for byte — with one pinned exception, `me_run_fat`'s no-editable-slice refusal. Moving callers from the first loop to the second is what `compat/`'s retirement did, and nothing compared them until this block |
| `chained_fixups` | `patch_macho`'s chained-fixups conversion, against a fixture only a modern linker can produce. `SKIP`s (exit 77) on a host that can't emit chained fixups — 10.9 included — so it's real coverage on a modern host and an honest no-op on the target |
| `characterize` | **build equivalence**: the pipeline's output over `fixture.macho` must match `EXPECTED` |
| `cli_test` | `drydock-macho-rewrite`'s own CLI: `--capabilities` (including that every `statement` row it advertises is one the parser actually accepts, and that the one mutating form is advertised at all), the two read-only verbs, and one exemplar per statement the bare `FILE OUT` form implements. `rpath insert`, `segment rename` and `swift-abi set` get more than one exemplar each, because each has an observable the exemplar alone cannot pin: `insert` is only correct if the new search path lands FIRST (an `append` of the very same path, asserted to land LAST, is what rules out a silent downgrade), `segment rename` has to rename each section's own copy of the segment name (`drydock-macho-rewrite info` does not print those, so a purpose-built reader does) and has to work on a fat container, and `swift-abi set` has to move the tag bit without disturbing the rest of the word. It also holds the fat classification: a slice is read as a 64-bit Mach-O from its own bytes, never from the `cputype` its `fat_arch` declares. **Count that radius along a named axis or it comes out wrong** — "two shapes" was the miscount, and it is the one this branch kept making. There are two DIRECTIONS (declared 32-bit over 64-bit-Mach-O bytes; declared 64-bit over bytes that are not), and along *(direction × whether an `arch` directive names the slice)* that is **four** behavioural cells, all four asserted here. Along *(direction × slice byte-shape)* it is **six**, because direction B has five byte-shapes (32-bit Mach-O, non-Mach-O, truncated, `MH_MAGIC_64` with load commands that do not fit, zero-length) and not one; three of the six are asserted here — direction A's, plus direction B's 32-bit-Mach-O and non-Mach-O — and the other three are driven through both fat loops by `change_dylib_test.sh`'s "two fat loops" block |
| `leaf_tool_crashes` | regression coverage for heap-overflow/out-of-bounds crashes found by code review in `add_version_min`, `retag_swift_classes` and `patch_macho` after each was converted onto `src/image.h` — hand-built fixtures that pass `mi_open`'s load-command validation cleanly while still containing a section/offset a tool used to dereference unconditionally. Also holds `drydock-macho-rewrite`'s load-command rewriters (the `dylib`, `rpath`, `load-command` and `segment` statements) to refusing, byte-for-byte unchanged, an image with no section data, and `info` to calling its header pad unknown. The two `grow` cases that stood beside those — an image with no section data, and one whose first section lies past its end, where `fsize - insert` once wrapped into a SIGSEGV — moved into `grow_test` with the verb, as `test_grow_refuses_an_image_with_no_section_data` and `test_grow_refuses_a_section_past_the_image`: the bug is in `mg_grow_header`, and no CLI can force a grow any more |
| `translate_test` | `compat/translate.sh`, the old-grammar-to-`drydock-macho-rewrite` translator the wrappers source: one assertion per translation, pinning the EXACT emitted command line (every flag of all six tools, every `-strip-lc` KIND, the mixed-family `lc`/`dylib`/`rpath` ordering, `install.sh`'s production line, the quoting, every refusal's origin message, and both capacity caps). Also checks every statement/KIND the translator can emit against `drydock-macho-rewrite --capabilities` rather than assuming they agree, and re-runs one translation under `/bin/ksh` so a bashism fails here rather than on the target |
| `wrapper_test` | the six `/bin/sh` wrappers that replaced `patch_macho`, `change_dylib`, `add_version_min`, `rename_segment`, `retag_swift_classes` and `fix_macho`: the grammar each translates, the exit codes it maps back to the C tool's (`patch_macho`'s flat 1 where `drydock-macho-rewrite` returns `EX_FAIL`, or `EX_REFUSED`, which is already 1; `rename_segment`'s 2 for "nothing matched"; `retag_swift_classes`' silent skip of a non-Mach-O), and the stdout it reshapes. Every assertion names the divergence it closes, which `compat/README.md` records. Also parses every wrapper under `/bin/sh` **and** `/bin/ksh`, the same second-shell cross-check `translate_test` does |
| `known_callers` | **the gate for the wrappers**: every known caller of the six historical tools, replayed end to end — `mavericksforever.com/claude/install.sh`'s generated `/usr/local/bin/claude` wrapper first, then the repo owner's local `-insert` variant and `magic-trackpad2`'s recorded invocations — plus the atomicity property a mixed-family refusal must keep (the caller's file untouched). Each pipeline's result is pinned to the SHA-256 the **C binaries built from the last commit carrying all six `.c` files** produced from `fixture.macho` on real 10.9, the same device `EXPECTED` uses. A wrapper that passes the test suite but breaks a real caller is a failure |
| `live_test` | `src/live.h`, the header-only malloc-free query surface for `avxemu`: queries run against this test binary's OWN loaded image (`_dyld_get_image_header` etc.), and a separate compile-and-`nm` check proves a translation unit that includes only `live.h` stays free of `malloc`/`free`/stdio |
| `raise_corpus_test` | host (the 10.9 build its table names; SKIPs elsewhere): raises a copy of every x86_64 dylib and bundle under `/usr/lib`, `/System/Library/Frameworks` and `/System/Library/PrivateFrameworks`, and holds each one's exit status and announcement or refusal, with the counts of each, to `data/raise_corpus.tsv`. Each raised copy must verify, and every tenth must re-sign by `info`'s verdict. Rows are keyed on the sha256 of each file's x86_64 slice (`golden_match.awk`): only files with the contents the table was measured on are compared, and the counts compared are theirs; a file missing, added or changed by a system update is reported, not failed, and below half the table's files matching, the test SKIPs. `sh tests/raise_corpus_test.sh <bindir> update` rewrites the table; say in the commit why a row changed |
| `raise_oracle_counts_test` | host (as above): what each of the grow's five oracles (inits, lazy, exports, unwind, rebases) says of every original in that corpus -- held, skipped, or nothing to check -- held to `data/raise_oracle_counts.tsv`, keyed on contents as above. A decoder slip that stops an oracle holding turns it off without a word, and the corpus test cannot see that |
| `raise_runs_test` | host (10.9; SKIPs elsewhere): raised copies of libz, libxml2, libsqlite3, libcurl, libc++, CoreFoundation, Foundation, libarchive, libbz2 and libgmalloc, run by 10.9's own programs beside the originals: stdout, stderr and exit status must agree, and dyld must say it loaded the copy. Where `$CXX` cannot build the C++ driver, only the libc++ run is skipped, saying so; the test runs itself two more times, with `CXX=/usr/bin/false` and with a failing compiler that prints a marker its SKIP line must carry, to hold it to both |
| `mantle_raise_test` | host (SKIPs without `~/Downloads/OpenCode.app` or its x86_64 slice): the app's Mantle framework, on copies in `$TMPDIR`, taken through `fixups set classic`, `dylib append /usr/lib/libz.1.dylib` (no room in the header: it must report a raise, and `info` must show the pad grown and the new `LC_LOAD_DYLIB`) and `rpath replace` of its first `LC_RPATH` (appended first, as Mantle has none) by a 120-byte path; each step on the last, `verify` ok after the append and after the replace, the original byte-for-byte unchanged |
| `apple_silicon_signing_test` | host (Apple Silicon, CI's macos-26 runner included; SKIPs elsewhere): a dylib, a program linked to it and a program alone, built here for arm64 with a 16 KB header pad, edited by `dylib append` and run. A stale signature is SIGKILLed, a stripped one refused (SIGKILL or dyld's abort), a re-signed one runs. Without the pad, Drydock refuses an arm64 dylib or program, by `src/grow.c`'s messages. The unedited subjects must run first. Where an arm64 process lacks `CS_KILL` (GitHub's runner, a VM), the arm64 stale rows sign their program `-o kill`, and the stripped arm64 program is reported, not judged. `docs/apple-silicon-signing.md` has the full measurement |
| `raise_rich_test` | hermetic: a dylib built here with thread-local variables, C++ exceptions and vtables, Objective-C, a constructor and `-init`, a jump table, `__dso_handle` and its own header, a resolver and an absolute export, and stabs; the same code as a bundle; and a dylib with a segment past a vm gap. Each is raised by one page and by two and driven beside the original, whose output it must reproduce, and the stabs that hold an address must move by exactly the raise, the rest not at all. A part whose original fails its own checks (a linker's broken fixture) is skipped by name, with its comparisons |
| `hdrref_table_rule_test` | host (Mac OS X 10.9 on x86_64; SKIPs elsewhere): `hdrref_ab` reads the x86_64 slice of every dylib and bundle under `/usr/lib`, `/System/Library/Frameworks` and `/System/Library/PrivateFrameworks`, and every `MH_EXECUTE` under `/Applications`, `/System/Library/CoreServices`, `/bin`, `/sbin`, `/usr/bin`, `/usr/libexec` and `/usr/sbin`, through `src/hdrref.c` and through a second copy built without its jump-table rule. `mhr_confirm`'s answer and `bad.addr` must be the same in every file; over every target, `mhr_confirm_each` must pass both copies the same candidates, and the rule may change a verdict only from `MHR_CONFIRMED` to `MHR_UNCONFIRMED`; and it must change at least one, or the second copy still has the rule. Prints the counts (here, 219 candidates in 46 of 3,192 files); about 100 seconds |
| `symbol_rename_test` | hermetic: x86_64 objects built with 10.9 flags, renamed, linked with ld64.lld and **run**: a definition moved aside behind a forwarding stub, an undefined reference redirected, a local symbol, a 4,096-character NEW, names moved across sort order (also through `ld -r`), a fat object with one slice selected (the other byte-identical; that case SKIPs where the compiler cannot build `x86_64h`); refusals pinned by message: OLD absent and its `allow-unmatched` pass-through, NEW present, OLD equal to NEW, a linked executable, `rpath append` and `target 10.9` on an object, a string table that is not last |
| `archive_rename_test` | archives built with clang22's `llvm-libtool-darwin`, `llvm-ar` and `llvm-ranlib`, renamed, linked with `-l` and **run**; a caller's undefined reference renamed with the definition; unchanged members byte-identical; the rebuilt index compared with `ranlib`'s own over the output (on Darwin 13 the index date and the string padding 10.9 leaves uninitialised are masked; strict elsewhere); OLD only referenced; an index-less `ar rcS` archive; an object padded inside its size; refusals pinned by message: NEW defined in two members, OLD and NEW in one member, OLD in no member and its `allow-unmatched` pass-through (byte-identical, junk index padding kept), `rpath append`, an unselected arch, a truncated archive, a bitcode member, a universal archive and a 32-bit member (the last three SKIP where the compiler cannot build them) |
| `uuid_stamp_test` | x86_64 programs and a dylib built with 10.9 flags, stamped by `uuid set stamped` and read back with `info` — **never run**, so it needs no Rosetta: the marker and version (from `VERSION`, else `UPSTREAM_VERSION`, as CMake reads it), determinism, a stamp written first surviving a later raise and a later `load-command delete uuid` leaving nothing to stamp, no `LC_UUID` with and without `allow-unmatched`, and a two-slice file stamped per slice and with `arch` |
| `xcode_goldens_test` | the fixtures under `xcode/fixtures` are whole: each holds its project, skeleton, targets, both tools' exit statuses and goldens, and either Foundation's reading or plutil's refusal, and no golden holds a host path. The goldens are the real tools' output, recorded on 10.9 by `scripts/xcode-goldens.sh` (Foundation, shipyard's `mavericks-xcode-inputs`, and `mulle-xcode-to-cmake`, run, not read). The `mulle-*` fixtures were written by an agent that had read mulle's source; every expected output in them comes from running the real mulle, none from the source. The `settings-*` fixtures (real sources, no skeleton) and the three real projects also hold what Xcode itself says of them, recorded on a macOS runner by `xcode-settings-goldens.yml` (`scripts/xcode-goldens.sh --settings`): `-showBuildSettings` per target and configuration, and for built fixtures the x86_64 compile line per language and every header map (none needed under `USE_HEADERMAP = NO`), and with a `macros` line in `capture.txt` clang's `#define` or `#undef` of each name; `CATALOG.txt` holds the setting names that Xcode knows and `TOOLS` names it. `xcode/fixtures/PENDING` lists settings fixtures no comparison test reads yet (B2's, planned in `B2-CAPTURE.txt`); only those may be uncaptured, holding no golden. Controls: an unknown `PENDING` name, an uncaptured fixture holding a golden, a missing and a malformed macros golden |
| `xcode_goldens_capture_test` | Any host but the 10.9 guest (`not-in-guest`: it has no `python3`): `scripts/xcode-goldens.sh --settings` with its `XCODEBUILD`, `XCRUN`, `PLUTIL` and `GETCONF` hooks naming a fake Xcode made in the test, on copies of three settings fixtures. A run whose one built fixture's build exits 65 still captures the fixtures before and after it, keeps that fixture's goldens, leaves `CATALOG.txt` and `TOOLS` the same files (no `.new`), exits 1, and lists in its failures file the fixture, then `CATALOG.txt` computed but not rewritten, then `TOOLS` not rewritten, and nothing else; no `built` marker is left. Its control, the same run without the failing fixture, rewrites both. Built fixtures with a fake clang: the compile line with its plumbing dropped, the empty header map, `golden.macros` from `-E -dM` with `-c` taken out, run from the copy (`#undef` for a name it lacks); `USE_HEADERMAP = NO` with no map captured; `under with space` puts the copy and `SYMROOT` in `NAME/with space`. Refused, naming the fixture: a build writing no map otherwise, `macros` for kind `show` and `under a/b` (no `xcodebuild` run for those two) |
| `xcode_plist` | `drydock-xcode plist-dump` on every fixture under `xcode/fixtures` equals its `golden.plist.txt`, Foundation's reading as `scripts/plist-canon.py` writes it; the fixture plutil refused, and the XML one Foundation reads, are refused (drydock reads ASCII plists only). Hand-written plists cover every construct, and each malformed one is refused naming its line and column. `xcode_plist_gmalloc` (macOS) and `xcode_plist_asan` (where ASan runs) repeat it under guard malloc and AddressSanitizer |
| `xcode_inputs` | `drydock-xcode inputs` on every fixture under `xcode/fixtures`, laid out as its skeleton, writes `golden.inputs.json` byte for byte where `mavericks-xcode-inputs` wrote one, and refuses (exit 1, no file) where it refused. Where only `mulle-xcode-to-cmake` failed (a missing group child, `ATTRIBUTES` not a list, an unknown `isa`), and on the XML project, it refuses too, by name. Each refusal case names the object or path at fault, a group cycle above a `SOURCE_ROOT` group included (both real tools accept the two such fixtures; a walk without a bound looped on them); target order is `compare:`'s, and names it cannot order are refused; usage errors exit 2. Group chains generated at test time, each under a time limit: 120000 groups without paths resolve (a recursive walk overflowed its stack), and chains whose joined path outgrows `PATH_MAX` are refused naming the group, before memory grows with depth times length. With `DRYDOCK_XCODE_STATS=1`, a test-only hook, drydock-xcode prints the bytes it kept for paths and the group steps it walked: 2000 groups each `.` or `a/..` under a 250-character path keep nothing of their own (each copied the whole path before), `x` and `..` in turn keep bytes in proportion to the groups, 200 files under 1000 groups walk steps in proportion to files plus groups, not their product, `SOURCE_ROOT` groups the spelling climbs past keep bytes in proportion to their number, and 1000 branches of too-long spellings under them keep fewer bytes than the project has. Output is capped at 256 MB, as the project is (a test-only `DRYDOCK_XCODE_OUTPUT_CAP` lowers it): on a phase listed several times, at the larger of the bytes the entries hold and the file's size the file is as uncapped, one byte under is refused naming the target, with no file, and a path of tabs passes the cap only in the writing; 800 x 400 entries under a 900-byte directory are refused at the real cap before holding more. `xcode_inputs_gmalloc` (macOS; the 120000-group chains left out) and `xcode_inputs_asan` (where ASan runs) repeat it under guard malloc and AddressSanitizer |
| `xcode_export` | `drydock-xcode export -r -t T... sexport project.xcodeproj`, run in every fixture under `xcode/fixtures` laid out as its skeleton, prints `golden.export.txt` byte for byte where `mulle-xcode-to-cmake` exited 0, and refuses (exit 1, nothing printed) where it failed. Refusal is the union of both tools: the 26 fixtures mulle printed but `inputs` refuses are named, each with its reason. Shipyard's line-shape checks, as awk, read drydock's output exactly where they read mulle's, and read the real projects'. Constructs no golden pins (a `./` in a group path, a non-empty `projectDirPath`, a data model in Resources, unknown characters) are refused by name; argument shapes and usage errors (exit 2) are covered. The group cycles above a `SOURCE_ROOT` group and the generated chains are refused or printed as `xcode_inputs` says, and a spelling longer than `PATH_MAX` where the resolved path is not (groups above a `SOURCE_ROOT` group) is refused naming the first group, from the top down, whose spelling outgrows it; the output cap is held as `xcode_inputs` says, refusing with nothing printed, a repeated Headers phase's directories passing it only in the writing; `xcode_export_gmalloc` and `xcode_export_asan` repeat it as `xcode_inputs`'s variants do |
| `xcode_xcconfig` | `drydock-xcode xcconfig-dump FILE --root DIR` (test-only) prints the `settings-xcconfig` fixture's two files as the hand-written `expected.xcconfig-dump.txt` (includes spliced at their line; values trimmed; a trailing `//` comment and `;` dropped; `#include?` of a missing file skipped). Refused, exit 1 naming `FILE:LINE`: an include cycle, includes nested over 32 deep, an include whose real directory or file is outside the root (a `..` that leaves, an absolute path, a symlinked file or directory; a `..` that stays inside is read), each cap alone by its own message, under a time limit: a diamond of includes reading past 64 MiB in all, a file past 16 MiB (one of 16 MiB read), past 4194304 lines in all, past 1048576 assignments (1048576 read; left out under guard malloc); a byte not UTF-8 (a surrogate among them, named in an included file too; UTF-8 read); an optional include into an existing directory outside, or of it (into a missing one, skipped); a `"` before a `//`, a backslash escape in quotes, a name with a leading digit, and any line that is not blank, a comment, an include or `NAME[cond]* = value`; usage errors exit 2; `xcode_xcconfig_gmalloc` and `xcode_xcconfig_asan` repeat it as `xcode_inputs`'s variants do |
| `xcode_settings` | `drydock-xcode settings --target T PROJECT.xcodeproj` on every fixture, target and configuration with a `golden.settings.T.C.txt` (the `settings-*` fixtures copied, the three real projects laid out as their skeletons, with `--xcode 27`), given directories for `@BUILD@`, `@SDK@` and `@DEVELOPER@`: every key the target's or project's configuration or their `.xcconfig` files set that Xcode prints is printed (the keys read by `plist-dump` and `xcconfig-dump`, not by `settings`), every built-in is printed, nothing else is but Xcode's defaults and rules (`xcode_defaults`), and each line equals the golden's, none skipped. Positive controls: a golden one value off, a set key left out, and an extra key are each seen. By name: levels shadow in order, `$(inherited)` with nothing below keeps its space, and without `--arch` no `[arch=...]` condition applies (as `-showBuildSettings`) while `--arch x86_64`, `arm64` and `i386` choose theirs; `sdk` and `config` conditions apply. Refused, exit 1, nothing printed, naming the setting and where it is set: reference cycles (the fixture, a self-reference, three), an unknown operator, an `.xcconfig` include cycle or escape, conditions no golden pins, a `$` not before a bracket, an unterminated reference, two operators, a dictionary value, a value needing `--build-dir`, `--sdk-path` or `--developer-dir` when not given (without them, the built-ins needing them are not printed), a configuration, target or Xcode era drydock lacks, and a non-`macosx` SDK. Generated: 40-deep doubling is refused at the output cap, lowered and real, under a time limit; references 256 deep resolve and 257 are refused, and 250 settings each nesting references 62 deep in its value are refused at 1024 frames in all (the version before crashed on the stack), while 12 resolve. Hostile values, each exiting 0 or 1 under a time limit with at most the cap printed, lowered or real: an `.xcconfig` of 10,000 more keys (all printed; refused at a cap of 100000), a value of a megabyte from an `.xcconfig` or the project (printed whole; refused at 1000000), a list of 100,000 elements from either (joined; refused at 100000), `$(inherited)` through 32 files of includes (refused, as no golden pins it), `$(` unterminated and 100,000 of them nested (refused), and a value not UTF-8 from either (refused). A search path's verbatim join is pinned, a golden one quote off seen. Usage errors exit 2; the man page states the arch rule; `xcode_settings_gmalloc` and `xcode_settings_asan` repeat it as `xcode_inputs`'s variants do |
| `xcode_defaults` | `src/xcode/defaults_27.h`, Xcode 27.2's defaults table, is exactly what `scripts/xcode-defaults.sh` (sh and awk) prints from the committed goldens, and a golden one value off makes another table. `drydock-xcode settings` on every fixture, target and configuration with a settings golden (the real projects with `--xcode 27`): every line printed equals the golden's, none skipped, over 12000 lines, and every table, rule and built-in name the golden prints with a value is printed; controls: a value off and a table name left out are seen. Xcode 27.2's rules by name, a row per fixture that pins them: `ARCHS_STANDARD` by `MACOSX_DEPLOYMENT_TARGET` (10.7 to 10.12 `arm64 x86_64`, 27.2 `arm64`), `ARCHS` filtered by `VALID_ARCHS` (iTerm2's `x86_64`), an empty `GCC_VERSION` (iTerm2's target-level `""`) the default compiler, the default search paths before the levels' own, `INSTALL_PATH` through the default `LOCAL_LIBRARY_DIR`, `IS_UNOPTIMIZED_BUILD` by `GCC_OPTIMIZATION_LEVEL` (`YES` at `0`, `settings-flipped`'s, `NO` at `s`, `3` or none, for the product types a golden shows each in; another level or product type, or `GCC_OPTIMIZATION_LEVEL` under any condition, `[arch=*]` and `[arch=x86_64]` with and without `--arch`, left out, a reference to it refused); names left out of the table each shown by a golden where no level sets them; the standards' `compiler-default` with no table value, Xcode passing no `-std=` for it. Refused, exit 1, nothing printed, naming the setting: another deployment target, a level's `ARCHS` naming what `VALID_ARCHS` lacks, a `VALID_ARCHS` leaving none, `ONLY_ACTIVE_ARCH` not `NO` (iTerm2's Development), `ENFORCE_VALID_ARCHS` not `YES` or `EXCLUDED_ARCHS` set, another compiler, default search paths off, a level's search path without `--build-dir`, a product type other than the four the table is checked for (a unit-test bundle, a dylib), a level referring to a name the table refuses for the target's product type, one Xcode knows that a golden of that type, a target and configuration, prints with a value no level of it assigns or composes through `$(inherited)`, or of which no golden of that type shows the default (`$(FULL_PRODUCT_NAME)`, `$(inherited)` of `INSTALL_PATH`, an application's `$(CONTENTS_FOLDER_PATH)`, `$(GCC_SYMBOLS_PRIVATE_EXTERN)` and `$(inherited)` of `LD_RUNPATH_SEARCH_PATHS`, a static library's `$(OTHER_CPLUSPLUSFLAGS)`), and a level setting a name of the directory chain the table flattens (`BUILD_DIR`, `CURRENT_VARIANT`, `EFFECTIVE_PLATFORM_NAME`); empty, not refused: a known name every golden of the type showing it shows empty (a static library's `$(inherited)` of `OTHER_LDFLAGS` and `$(CONTENTS_FOLDER_PATH)`, a framework's `$(inherited)` of `LD_RUNPATH_SEARCH_PATHS`, as ColorPicker's golden), `BUILD_STYLE`, printed empty, and a name Xcode does not know, while `CONFIGURATION_BUILD_DIR`, which everything derived from it refers to, moves `BUILT_PRODUCTS_DIR` and the search paths. The generator refuses a golden out of bytewise order and a built-in formula of `settings.c` it cannot read, a golden of no target in its project, a golden printing `OTHER_LDFLAGS` unassigned makes it refused, dropping `settings-inherited-bottom`'s `OTHER_CFLAGS` assignment changes the table, and the lists are checked for the names they must and must not hold. Eras: `LastUpgradeCheck` 2700 is Xcode 27; ColorPicker's 0900 and iTerm2's 0700 and 1000 are refused naming the era and the tables drydock has, and resolve with `--xcode 27`; `--xcode 26` is refused. The man page states the rules; `xcode_defaults_gmalloc` and `xcode_defaults_asan` repeat it as `xcode_inputs`'s variants do |
| `xcode_flags` | `drydock-xcode flags --target T --language L PROJECT.xcodeproj` on every `settings-*` fixture target and language with a `golden.flags.T.L.txt` (29, Xcode 27.2's x86_64 compile lines; one `fixtures/PENDING-FLAGS` lists, its compile waiting on a later lift, is required to be refused past its header maps, its standards, its optimization level and its warnings instead), given directories for `@BUILD@` and `@SDK@`: the arguments equal the golden's in order once the test drops, by listed and justified rules each seen to fire, the compiler, `-c SRC`, the cache arguments and `settings-per-file`'s per-file flags (the header maps and implicit `DerivedSources` paths compared with nothing taken out), and rewrites the shared precompiled header to the project's prefix header; a golden with no `-std=` (the standard left unset) is compared with Apple clang 27.2's own standard's `-std=` where a set one goes, read off `settings-std-default`'s `golden.macros.Default.LANG.txt` by ISO C's and C++'s `__STDC_VERSION__` and `__cplusplus` (gnu when `__STRICT_ANSI__` is undefined): `gnu17` in C, `gnu11` in Objective-C, `gnu++14` in C++ and Objective-C++, each also given unset by `settings-empty`; `c99` and `gnu++0x` give `settings-compile` On's `-std=` lines, in `settings-standards`' Gnu99 set to them compiling as its golden otherwise, `gnu++0x` with `-fno-cxx-modules`; `GCC_OPTIMIZATION_LEVEL` `3` and `s` give `settings-compile` On's `-O3` and Off's `-Os` in each language, in `settings-empty` set to them compiling as its golden otherwise, and `0` (`settings-flipped`'s `-O0`, in C and Objective-C) is refused in C++ and Objective-C++; `settings-warnings`' Census, Flipped and Plain compile as their goldens, a warning's value none sets (`CLANG_WARN_COMMA = YES_ERROR`, `CLANG_WARN_OBJC_IMPLICIT_RETAIN_SELF = YES_ERROR` in C too) refused, `WARNING_CFLAGS` refused beside `-fobjc-arc` or a set standard's arguments, a pair of `GCC_GENERATE_DEBUGGING_SYMBOLS` and `DEBUG_INFORMATION_FORMAT` no golden shows refused, and the goldens checked to show the warnings left unset alike across product types and with ARC, which flags generalises. Positive control: a define one letter off is seen. Pinned by name: a quoted path with a space is one `-I`, `\"` splits as Xcode splits it, an empty define; `settings-spaced`, laid out under `with space` as its `capture.txt` says (its `--build-dir` too), and `settings-quotes` compile as their goldens, and their arguments, read back one a line, reach `cc -E` whole (a spaced `-I` finds its header, `-DA=x y` defines `A` as `x y`; a `cc` that does not work fails, but on 10.9 with no developer tools, the guest, where it is said and skipped); generated, a project path's space stays in its word in a definition and a search path, through `$(inherited)` too, and a `--build-dir`'s in Xcode's default search paths; quotes opening within a definition's word as `settings-quotes`. Refused, exit 1, nothing printed, naming the setting, its value and where it is set: a value no golden pins (`GCC_OPTIMIZATION_LEVEL = 7`), a C or C++ standard set to `compiler-default`, a compile setting no golden shows set (`CLANG_ENABLE_MODULES`), `WARNING_CFLAGS` beside a set standard's `-std=` and `USER_HEADER_SEARCH_PATHS`, a single quote, a stray backslash, an unterminated quote, a recursive search path, `OTHER_CFLAGS` in C++, a prefix header with a quote, a quote shape `settings-quotes` does not show in a definition (a quoted part opening a word and going on, two in a word, an empty one, a quote or backslash within quotes, a backslash beside a quoted part, unterminated), a tab or `$` in one, a quote opening within a word of `OTHER_CFLAGS` or `HEADER_SEARCH_PATHS`, a project path's space in `OTHER_CFLAGS` or `USER_HEADER_SEARCH_PATHS` (through `$(inherited)` too), a space or quote another setting's reference splices in (the project's own, `PROJECT_DIR` set by a level, also through `SRCROOT` (a `-DEVIL=1` in it kept out), `CONFIGURATION_BUILD_DIR` set by a level through `BUILT_PRODUCTS_DIR`, through an operator or `$(inherited:lower)`), `"a\"b"` in `OTHER_CFLAGS`, a project path holding a quote, backslash or `$` in a definition, an argument with a line break, an unknown name a level sets that is named as a compile setting (`PER_ARCH_CFLAGS_x86_64`, `GCC_ENABLE_OBJC_GC`; a project's own name is ignored), an arch `ARCHS` lacks (the fixtures copied with `ARCHS = x86_64`, the capture's override, and without it refused), a setting refused for the target's product type (an application), an arch but x86_64, and no `--build-dir` (the header maps' directory needs it) or `--sdk-path`; output past the cap. Hostile values, each exiting 0 or 1 under a time limit with at most the cap printed: 10,000 keys no compile setting's name (no argument), `OTHER_CFLAGS` assigned 10,000 times and `$(inherited)` through 32 files of includes (refused), an argument of a megabyte (one, whole; refused at a cap of 1000000), 100,000 definitions (each a `-D`; refused at 500000), `$(` unterminated, alone and 100,000 nested, and an argument not UTF-8 (refused). `classify` gives every name of `CATALOG.txt` `translated` or `no-effect` and a name Xcode lacks `unknown`. Usage errors exit 2, a closed stdout 1; the man page states the rules; `xcode_flags_gmalloc` and `xcode_flags_asan` repeat it as `xcode_inputs`'s variants do |
| `xcode_hmap` | `drydock-xcode hmap --build-dir B --target T PROJECT.xcodeproj` on every `settings-*` fixture target Xcode built (20 targets, 120 maps): the files written are exactly those its `golden.hmap.T.ROLE.txt` name, at Xcode's paths `B/project.build/CONFIG/T.build/P-ROLE.hmap` (`P.hmap` the traditional map), `P` being `PRODUCT_NAME` (`settings-operators`' differs from its target's name), and `hmap-dump` of each equals its golden, Xcode 27.2's map as `scripts/xcode-goldens.sh --hmap-dump` printed it. Positive control: a map one key off is seen; the four maps `flags` passes are files `hmap` wrote. `hmap-dump` reads a hand-made map in each byte order and refuses, exit 1, nothing printed: truncated, shorter than its header, a bad magic, version 2, a reserved field set, 3 and 0 buckets, a string table or key offset past the file, an unterminated string, a key moved before the bucket its hash names (clang's lookup does not reach it), a key not UTF-8, a tab. Refused, exit 1, no map written, by `hmap` and `flags` alike, naming the setting, its value and `target:Release`: each header-map setting at a value no golden pins (`USE_HEADERMAP = NO`, `HEADERMAP_INCLUDES_*` `NO`, `ALWAYS_SEARCH_USER_PATHS = NO`, `HEADERMAP_USES_VFS = YES`, a `CPP_HEADERMAP_FILE*` set, `DERIVED_FILE_DIR` and `TARGET_TEMP_DIR` set); by `hmap`, naming the headers: a `PRODUCT_NAME` other than the name of a target whose headers are mapped, two headers one key names (`B.h` and `b.h`, as clang looks keys up case-insensitively; `a.h` twice), a header in two Headers phases, a script phase's outputs (none: written), a target name taking `TARGET_TEMP_DIR` out of `--build-dir`, a `--build-dir` that does not exist, a symbolic link under it leading out (nothing made), a Headers-phase header no group holds, `ATTRIBUTES` `(Public, Private)` and `(Project)`, another target with public headers that is a framework or whose `PRODUCT_NAME` is not its name, a `sourcecode.cpp.h` header and a `.h` without a type. `flags` is refused with `hmap`'s reason wherever `hmap` refuses: every target of the three real projects with `--xcode 27`, and copies taking iTerm2 3.2.9's `SSKeychain` (a header in two Headers phases) and ColorPicker (a framework's public headers) to the header maps' own refusal. Hostile maps for `hmap-dump`, each exiting 0 or 1 under a time limit with at most the cap printed: 2^31 and 2^32 - 1 buckets, a string table at 2^32 - 1 and at the file's end, strings at its last byte (empty) and one past it, a key with no NUL before the end; 131072 keys of one hash (dumped; a lookup per key took minutes before), with a key past an empty bucket and a key twice, in either case, not reached; and keys sharing a string of a megabyte, refused at the cap, lowered and real (rows of 3 MB each, an unbounded dump before), 8 rows of 3000 bytes printed at their size and refused a byte under. `hmap` of a target with 10,000 more headers writes its maps (each at most the cap) and refuses them all, writing none, at a cap a byte under the largest. 24 headers `dup.h` in one phase are refused in the order drydock reaches them, whatever the host's `qsort` does with equal keys: `own-target-headers` d00 to d23, `project-headers` (the group walk, last child first) d23 to d00. Usage errors exit 2; the man page states the rules; `xcode_hmap_gmalloc` and `xcode_hmap_asan` repeat it as `xcode_inputs`'s variants do |
| `xcode_describe` | `drydock-xcode describe --target T PROJECT.xcodeproj`, read by `tests/xcode/lib/json-check.sh` (sh and awk; itself checked to read a document and to refuse a trailing comma, a key twice, a bad escape, a raw tab, trailing text), on every settings fixture's targets (the `settings-*` copies with `ARCHS = x86_64` and their standards set, the three real projects laid out as their skeletons, with `--xcode 27`), each with its golden's configuration and `--arch x86_64`: 22 described, the head `schema`, `xcode`, `configuration`, `sdk`, `arch` and the target's keys in order, its settings exactly `settings`' lines, each origin exactly the one `settings --origins` (test-only) prints for it, its flags exactly `flags`' arguments for each language its sources use and no other, each paired with exactly the setting `flags --origins` (test-only, its arguments checked equal to `flags`') pairs it with, `builtin` or one `classify` calls translated, its sources, headers and resources exactly `inputs`' entries in order, a source's language equal to the test's oracle, its extension, which is itself checked against each golden compile's `-x`, and null when not compiled, `settings-per-file`'s `main.c` with its `COMPILER_FLAGS` split, `'-DSPACED=a b'` one argument as its golden compile has it; the 10 others refused, exit 1, nothing printed, with `inputs`', `settings`' or the first refusing `flags`' message byte for byte. Each of the 29 golden compiles' sources has the golden's `-x` language. Positive controls: a setting value one letter off is seen; pinned, one origin of each kind (`settings-xcconfig`'s `XC_TARGET` `target-xcconfig:config/target.xcconfig:2`, `settings-levels`' `project:Release`, `target:Release`, `default:27`, `builtin`) and `-x` from `builtin`, `-Os` from `GCC_OPTIMIZATION_LEVEL` (unset, so not among the settings), `-DPLAIN` from `GCC_PREPROCESSOR_DEFINITIONS` (among them); json-check's refusals each seen. Two targets are each as described alone, in the order given; `mulle-header-visibility`'s headers carry `public`, `private` and `project` (`(Public, Private)` private) and no flags; `mulle-lproj-two-languages`' resources their variant or null; `mulle-non-ascii-path`'s paths are as `inputs` writes them. Generated: `COMPILER_FLAGS` with `"..."` and `'...'` words; `explicitFileType` before `lastKnownFileType`; a C-only target described with `c` alone though `flags` refuses `c++` for it. Refused, exit 1, nothing printed, naming the source or setting: a file type no language (`sourcecode.asm`), an `explicitFileType` not a string, `COMPILER_FLAGS` with a double quote within single quotes, a single quote within double quotes, an unterminated single quote, a stray backslash, a quote within a word, a `$(...)` reference, a tab, an empty quoted word, or not a string (which `inputs` still reads); a C standard set to `compiler-default` and an arch but x86_64, as `flags` refuses them; no `--build-dir`; a target the project lacks; an `.xcconfig` not in UTF-8 (as `settings` refuses it) and a value not UTF-8 from a path (`--build-dir`), naming the setting; output past the cap. Hostile values, each exiting 0 or 1 under a time limit with at most the cap printed: a value of a megabyte and a list of 100,000 definitions (described; refused at a cap `settings` and `flags` pass and at one they do not), and a value not UTF-8 (refused). A tab, a quote and a backslash escaped, `é` as it is. Usage errors exit 2, a closed stdout 1; the man page states the rules; `xcode_describe_gmalloc` and `xcode_describe_asan` repeat it as `xcode_inputs`'s variants do |
| `xcode_iterm2_tables` | iterm2's own CMake tables, the settings it copied by hand from each Xcode target, held as `xcode/fixtures/{iterm2-3.0.15,iterm2-3.2.9,colorpicker-3.2.9}/iterm2-table.tsv` (`target`, `key`, `value`, `class`, `why`; a row per element of `INCLUDES` and `DEFINES`), each row classed `xcode` (copied from Xcode) or `iterm2` (iterm2's own: a CMake-only change, or a stand-in such as `sources/proto` first in `INCLUDES` for Xcode's header map), the why citing the iterm2 commit, comment or test. Every `xcode` row agrees with `drydock-xcode settings --xcode 27` (iTerm2's Deployment, ColorPicker's Release) through a key map (`ARC` from `CLANG_ENABLE_OBJC_ARC`, `C_STANDARD` and `C_EXTENSIONS` from `GCC_C_LANGUAGE_STANDARD`, `INCLUDES` from `HEADER_SEARCH_PATHS` relative to the project, and so on; clang's `gnu++0x` is `gnu++11`); an unset setting takes its empty value, which for `ARC`, `OBJC_WEAK`, `OPTIMIZATION` (`-Os`) and `PREFIX_HEADER` is checked against `flags` on `settings-standards`; one the defaults table refuses for the target's product type must say so in its why. `INCLUDES` (in the project) and `DEFINES` elements drydock resolves equal the `xcode` rows in order, read as words, never globs, and none is an `iterm2` row; the `INCLUDES` elements outside the project are pinned per target in order, each Xcode's default under the build directory, and any other, or any element still holding a `$`, fails naming it (controls: a level-set `/usr/local/include`, a `$(FOO)/include`, and unpinned build-directory and SDK paths); a scalar `iterm2` row must disagree with drydock. Counts are pinned per table and class (22, 48 and 4 rows; 61 `xcode`, 13 `iterm2`). Positive controls: twelve mutations of iTerm2 3.2.9's rows (a value off for five keys, `iterm2` rows made `xcode` (`sources/Metal/Support`, `sources/proto`, a define) and an `xcode` one made `iterm2`, an agreeing scalar made `iterm2`, an `xcode` row dropped, two includes swapped) are each seen; a row dropped or reclassed changes the counts; a `*` element in a directory holding a file stays `*`; and the judge's own cases (a refused unset name said and unsaid, `gnu++0x`, an `iterm2` row agreeing). The flags layer's key map (`-fobjc-arc`, `-std=`, `-O`, `-I`, `-include`, `-D`) reads `describe`, checked on `settings-objc`'s `Arc` and `NoArc` with a row off and a define missing seen; `describe` refuses all ten real targets today (header maps), each reason pinned byte for byte, so that a capture lifting one fails the test there, the point to compare its flags instead. `xcode/census.txt` is exactly what `scripts/xcode-census.sh` prints (`describe --all-refusals` on the ten, every refusal, paths as tokens), each target's first line its plain refusal as `describe_test`'s `first_line` has it; control: ColorPicker with `ALWAYS_SEARCH_USER_PATHS = YES` changes its lines and no others. `xcode_iterm2_tables_gmalloc` and `xcode_iterm2_tables_asan` repeat it as `xcode_inputs`'s variants do |
| `equivalence_produce_test`, `equivalence_compare_test` | `equivalence.sh produce` over stub tools, and `compare` over hand-made directories. `drydock-xcode`'s cases (`export` and `inputs` on the `names` fixture and on iTerm2 3.2.9, each pinned at exit 0, and `inputs` on `refuse-missing-file`, pinned at 1, its message kept as the output) are produced on every slice and compared byte for byte; `compare` refuses one output fewer than its floor of 39 |

## Run by the release job, not `ctest`

These read the packaged artifacts, so they run after packaging in `release.yml`:

- **`pkg_payload_test.sh`** — the `.pkg` installs exactly the two builds merged, both slices in every Mach-O, the docs and the updater. Every payload entry is owned by 0:0, every tool and the updater's executable is mode 755, the updater's executable is exactly x86_64 and arm64, and every arm64 slice carries `LC_CODE_SIGNATURE`. Reads the `.pkg` with shipyard's `pkg_read.sh`, so it runs on Linux.
- **`standalone_archive_test.sh`** — `drydock-<v>-macos-universal.tar.gz` is the `.pkg`'s tree without its manifest, every Mach-O universal and loading nothing from outside the system or itself, and the tool and every wrapper, run from a path with a space with a decoy `drydock-macho-rewrite` first on `PATH`, give the `.pkg`'s results. A wrapper through a symlink asks for `DRYDOCK_MACHO_REWRITE_COMPAT_DIR`. On a host that runs no Mach-O (Linux, where `release.yml` builds the archive) it checks the archive and runs none of it; the `modern-smoke` job runs it again on Apple Silicon, where it runs them.

## Not run by `ctest`: the by-hand sweeps

Three scripts here need more than a build tree and are run deliberately, on
real hardware, with their results committed or reported by hand:

- **`differential.sh`** runs TWO builds of these tools over hundreds of real
  Mach-Os and proves they behave identically. It exists for the "the work
  moved, the behaviour must not" shape of change. It compares bytes, exit
  code, stdout **and stderr** — so note that comparing a pre-wrapper build
  against a current one reports a **stderr** difference on every wrapper
  invocation, because printing the `drydock-macho-rewrite` equivalent there is the whole
  point of the wrappers. Read its report by category: bytes, exit and stdout
  are the ones that must be clean.
- **`compat-sweep.sh`** runs every enumerated argument combination of the six
  historical tools BOTH ways -- the old binary, and `compat/translate.sh`'s
  `drydock-macho-rewrite` command line(s) -- on the same input, and records what each did in
  `compat-matrix.tsv`: singles, ordered pairs and ordered triples of every
  flag (1110 combinations for `change_dylib`, 39 for `fix_macho`), plus every
  arity the four flagless tools distinguish, plus hand-picked cases the fixed
  vocabulary cannot reach (the capacity caps, `install.sh`'s production line,
  the chained `-rename_seg`). **Point its `<bindir>` at a build of the
  last commit carrying all six `.c` files**, the one whose subject is
  `compat: refuse chained -rename_seg, and make the matrix replayable`: all six are
  shell wrappers around `drydock-macho-rewrite` now, so a current build makes the "old
  side" a wrapper and the comparison close to tautological. (The commit
  `tests: add the real elision detector, aimed at the case that can elide`
  is the last one carrying the *pre-extraction* originals, from before
  change_dylib.c/rename_segment.c/etc. became thin argv-parsers over the
  shared `src/` library; it is not what `known_callers`' pinned digests were
  measured against and is named here only so both landmarks are on record.)
  The bindir it ran against is recorded in the matrix header.
- **`insert-dylib-diff.sh`** is the same shape of proof as `differential.sh`,
  aimed at `compat/insert_dylib.sh` instead of a same-repo refactor: it runs
  the wrapper and a real build of
  [`Wowfunhappy/insert_dylib`](https://github.com/Wowfunhappy/insert_dylib)
  (pinned at `bd221b8`, the same commit `compat/insert_dylib.sh`'s own header
  and `compat/README.md`'s divergence table are read from) side by side over
  real Mach-Os, sweeping `--inplace --weak --overwrite --strip-codesig
  --no-strip-codesig`, both positional arities, and `--all-yes` (which every
  invocation carries, not a swept on/off). Unlike `differential.sh`, it does
  **not** compare output bytes — `docs/prior-art.md` and this script's own
  header say why not — only exit code, stdout shape, which output path got
  written, and Mach-O validity. **Run 2026-09-20** against a `clang -O2
  -Wall` build of the fork's single `main.c` (the Xcode project was not
  tried; the direct compile worked first try) over 85 real files under
  `/Applications`, `/usr/lib`, `/usr/bin`, `/bin`, `/sbin` and `/usr/sbin`
  (720 comparisons): it found the interface differences already in
  `compat/README.md`'s table, plus three genuine ones that are NOT — noted
  here rather than folded into that table, which records deliberate
  divergences, not surprises. (1) `--inplace` together with an explicit
  3rd positional: the fork always writes in place, silently ignoring the
  name; this wrapper always writes the named file, ignoring `--inplace` —
  the two sides pick opposite winners, reproduced on every file tested. (2)
  On a header-pad-exhausted input the fork's header-growth trick needs
  `__PAGEZERO` to shrink and has none to shrink on any dylib (dylibs do not
  carry one) — it reports success anyway, and the file it wrote fails
  `drydock-macho-rewrite verify`'s own plausibility check; this wrapper then
  refused instead (`EX_REFUSED`, "only MH_EXECUTE can be grown"), leaving the
  input untouched, and now grows the dylib's header pad by raising its
  contents, verified. (3) On an unwritable `--inplace` target the fork's own
  diagnostic lands on ITS STDOUT (`main.c`'s `printf`, not `perror`); this
  wrapper's lands on stderr only — both still exit 1 having touched nothing.

`compat-matrix.tsv` is a **committed artifact, not a report**: five of the
six C sources were replaced with shell wrappers, and a later commit replaced
the sixth, `fix_macho`, so all six now exist as C only in
git history. The matrix and the SHA-256s in
it are what outlive them — as are `known-callers.sh`'s pinned pipeline
digests. Regenerate it only from a real 10.9 build of both families, and say
in the commit why a row changed.

**A grep for `macho9` will hit 1,213 of its lines, and that is correct.**
Those rows are a frozen measurement of what the historical C binaries did,
taken while this repo's own binary still answered to that name. Renaming them
now would falsify the record they exist to preserve rather than update it —
so `compat-matrix.tsv` (and its generator's own `refuser` column vocabulary in
`compat-sweep.sh`) keeps the old name on purpose.

That grep will also hit a handful of other files, and that is expected too: a
comment or test that narrates what the binary was called when something
happened, or quotes a command as it was actually run, keeps saying `macho9`
for the same reason a quotation keeps the words it quotes.

## `drydock-macho-rewrite`'s exit codes

`drydock-macho-rewrite` uses three exit codes throughout. `verify`, `info` and the
statement parser's KIND validation always have; a run's rewriting statements
get theirs from the shared rewrite drivers they lower to (`mr_apply_image`,
`mv_declare_minos`), which draw this exact same line themselves for
EVERY considered refusal they can reach -- not only the one an unmatched
operation reaches by default ("an operation matched nothing"), but every
refusal those two functions already had (bad magic, no room to grow, and
the rest of `src/rewrite.h`'s list). A run's own code comes from
`me_run` (`src/edit.h`), which draws the same line. Also documented
machine-readably in `--capabilities`' `exitcodes` line:

| code | meaning |
|---|---|
| `0` | success |
| `1` (`EX_REFUSED`) | `drydock-macho-rewrite` examined the input and declined ON PURPOSE — not a Mach-O, not plausible, an unsupported KIND/version, a `segment` NEW name longer than the 16 bytes a `segname` field holds, a grow `mg_grow_header` itself refused (its own "refuse rather than guess" rule), or an operation that matched nothing — refused by default unless the script opens with an `allow-unmatched` directive. There is nothing to roll back: the bare `FILE OUT` form writes nothing at all when it refuses, this case included, because its single write comes after the last statement and the final verify — and it never writes FILE at all. That was not always so. `dylib`, `rpath` and `lc` were verbs (since deleted), and under them a refusal was clean only for an ALL-MISS run: a run with one matching operation refused having already rewritten FILE. There is no verb left to be that way, and no form that still is |
| `2` (`EX_FAIL`) | everything else: a syscall or malloc failure, a usage error — genuinely something going wrong, not a considered refusal. ONE EXCEPTION: an allocation failure INSIDE `mg_grow_header` or `mg_plausible` (`src/grow.c`) is folded into `1` instead, same as every other reason either one refuses, on everything that reaches either one (`verify` and the bare `FILE OUT` form) — see `src/rewrite.c`'s comment on that fold |

The numbering is deliberately backwards from what first shipped (`0` ok, `1`
failed, `2` refused): `diff`, `grep` and `cmp` all reserve their highest code
for "the tool could not do its job", not for a normal, expected non-success
answer, and this repo now follows that precedent instead of contradicting
it.

Refusal is load-bearing throughout this codebase (`-grow` refuses rather than
widening a default case is a global rule, not a `drydock-macho-rewrite`-specific one), so a
caller that wants to script around "this file just isn't one `drydock-macho-rewrite` will
touch" versus "something is actually broken, investigate or retry" can check
for `1` specifically instead of scraping stderr text. Any existing caller
checking only `== 0` or `!= 0` is unaffected by this distinction's addition
regardless of which of `1`/`2` means which.

A `dylib`, `rpath`, `load-command` or `segment` statement (past the parser's
own KIND check) and `minos` hand their statement's code back through `me_run`
from the shared cores, `mr_apply_image` and `mv_declare_minos` (`src/rewrite.h`,
`src/version_min.h`). Those two use the very same `MR_REFUSED` (1) /
`MR_FAIL` (2) split this table documents -- `src/rewrite.h`'s
`MR_REFUSED`/`MR_FAIL` block states the rule and `mr_apply_image`'s own comment
names the sites that reach it, including several reached
through a helper's own nonzero return rather than a check written out in
that function -- so their exit codes ARE covered by the table above, exactly
as `cli/drydock-macho-rewrite.c`'s own `--capabilities` comment says. What the table's
prose does not spell out per statement is WHICH of the rewriter's many
considered-refusal cases fired -- that detail is on stderr, not in the exit
code, same as everywhere else in this table.

(They used to be forwarded from a `change_dylib`/`add_version_min`
SUBPROCESS, which returned a flat 0/1 with no refused/failed distinction at
all; the code is linked in now, and its exit codes DO make that distinction
today, which is a real, deliberate behaviour change for the two `compat/`
wrappers of the same names -- they forward this code verbatim, so a genuine
operational failure through either one now exits 2 where the old C tool
always exited a flat 1, apart from one case that reaches `change_dylib`
only: the fold in the table above's `2` row. See `compat/README.md`'s
"drop-in" section, which names this as one of its known exceptions.)

## EXPECTED, and what it is for

`EXPECTED` holds the SHA-256 of what the whole pipeline produces from
`fixture.macho`. **It was recorded from a native build on real 10.9 hardware.**

That is what makes it useful. There is no 10.9 runner in CI, so every build
there is a cross-build, and a cross-build has to be shown equivalent to a native
one rather than assumed to be. Comparing the *tools* is the wrong test — a 2014
clang and a 2026 one will never emit matching bytes. Comparing what the tools
*produce* is the right one, and it works because:

- the pipeline is deterministic (same input and flags, byte-identical output);
- a cross-built tool is x86_64 with a 10.9 **floor**, so it still runs on the
  modern host that built it — CI can execute what it just produced.

If `characterize` fails, either a tool's behaviour changed (update `EXPECTED`
deliberately, in the same commit, and say why) or this build is not equivalent
to the native reference. Do not update `EXPECTED` to make the test pass.

## Writing a test here: lessons from the cross runner

This suite went red on the modern cross runner (CI, or any host newer than
Mac OS X 10.9) seven separate times over the course of this project. Every
one of those seven was a bad assumption baked into a TEST, never an actual
defect in a tool. That track record is worth internalizing before adding a
new fixture or assertion here, because the same handful of mistakes keeps
reproducing the failure in new shapes:

- **A fixture built without `-mmacosx-version-min=10.9` asks a different
  question on a modern host than it does on 10.9.** A modern linker's
  defaults change the load commands it emits (see the next two points), so
  a fixture compiled with the host's defaults tests "whatever this host's
  toolchain happens to do today", not the 10.9 behavior the tool actually
  targets. Every fixture-building helper in this directory and in
  `change_dylib_test.sh` passes `-mmacosx-version-min=10.9` for exactly this
  reason — copy that pattern for any new one rather than reasoning about
  which particular default would otherwise bite.

- **Never parse `nm`/`otool` human-readable output as an oracle.** Their
  output format is Apple's to reformat at will, on any OS release, with no
  compatibility promise to a test script parsing it. When a fact about a
  binary is needed that a stable tool output (`drydock-macho-rewrite info`, `--capabilities`)
  doesn't already provide, write a tiny throwaway C program that reads the
  Mach-O structure directly (`ordinal_of.c`, `has_lc.c`, `has_bytes.c`,
  `mk2fat_overlap.c`, and others in `change_dylib_test.sh`;
  `tests/strip_version_min.c`, `tests/mkswift.c` and `tests/mkchained.c`, all
  three shared by `cli_test.sh` and `wrapper_test.sh`, are the same idiom
  pointed the other way — they write the structure, to build a fixture, rather
  than reading it).
  It asks the same question on a 10.9 host and a 2020s one because it depends
  only on the file format, not on any tool's text formatting.

- **A 2026 linker emits `LC_BUILD_VERSION` where a 2014 one emits
  `LC_VERSION_MIN_MACOSX`.** A fixture built to exercise "a binary that has
  no `LC_VERSION_MIN_MACOSX`" needs to check for the ABSENCE of that specific
  load command, not assume a normal build lacks it — a modern host's default
  build already lacks it (it emits `LC_BUILD_VERSION` instead), which makes
  a naive assertion pass for the wrong reason and silently stop testing what
  it claims to. See `cli_test.sh`'s `minos if-absent` fixture construction for the
  full story, including the failed first fix below.

- **`-Wl,-no_version_load_command` exists only on 10.9's `ld`.** A first fix
  for the point above tried this flag to suppress the load command at link
  time. It linked locally and broke the whole suite on the cross runner
  (`ld: unknown options: -no_version_load_command`) — trading one host
  dependency for a worse one, a hard link failure instead of a silently-wrong
  assertion. The fix that actually holds up on both hosts: build the fixture
  NORMALLY (portable) and then remove the load command by direct Mach-O
  structure surgery, with a throwaway C program compiled by plain `$CC`, no
  special flags. Any linker flag that isn't in this file already is
  guilty until proven portable — check it against a modern `ld` before
  relying on it, or avoid needing a special flag at all, as above.

- **Modern macOS SIGKILLs a resized binary** (code-signing enforcement: the
  signature made at link time no longer matches once the file is modified
  in place), so **"run the rewritten binary" assertions are 10.9-only.**
  Do not assume this — probe it. `cli_test.sh` establishes whether the
  CURRENT host enforces this by perturbing a copy of a binary that never
  went near drydock-macho-rewrite or change_dylib and observing the result (exit 137 means
  yes) before it ever runs a drydock-macho-rewrite-modified binary; the "still
  runs" assertions are gated on that probe, not on a Darwin version check,
  distinguishing "this host's OS policy" from "drydock-macho-rewrite broke the binary" —
  the same symptom (the child doesn't run) would otherwise look identical
  and either mask a real defect or fail a totally healthy build.

- **Assert the BEHAVIOUR, not which guard fired, because fixture byte sizes
  vary by toolchain.** Two different checks can both be correct refusals of
  the same underlying condition — see `change_dylib_test.sh` case 13
  (the fat-collision test): the read-side check in `mfat_parse` and the
  write-side check in `process_fat` can both legitimately catch the same
  malformed layout, and which one fires first depends on exact byte offsets
  a *different* host's compiler produced for the same source. Case 13 pins
  the observable outcome instead — refuses, leaves the input untouched,
  names the overlap in its message — never the specific code path or exact
  byte count that produced it. Where a fixture is entirely hand-built
  byte-for-byte (as the fat fixtures in `change_dylib_test.sh` mostly are),
  pinning an exact size or offset is fine — the risk is only when a
  compiler's own output feeds the assertion.

- **Mach-O name fields (`segname`, `sectname`) are `char[16]` and are NOT
  NUL-terminated.** A 16-character name legally fills the field with no room
  left for a terminator — the same trap `src/image.c`'s `name_eq` comment
  documents for the tools themselves, and it bites a fixture-building helper
  exactly as hard. `strcpy`/`sprintf` into one of these fields is wrong
  regardless of host (it writes past the field once the name is 16
  characters), but the two hosts disagree about what happens next: 10.9's
  clang lets the overflow silently land in the next struct member and
  carries on, while a modern clang wraps `strcpy` as `__strcpy_chk` under
  `_FORTIFY_SOURCE` and aborts (SIGTRAP) the instant it detects the
  overflow — so the fixture generator itself dies before writing the file,
  failing the test on the cross runner while it passes natively (this
  suite's eighth cross-runner-only failure: `tests/leaf-tool-crashes.sh`'s
  `mkfixture.c` wrote `"__objc_classlist"`, exactly 16 characters, via
  `strcpy(s->sectname, ...)`). Use `memcpy` with a length capped at 16 and
  zero-fill the rest, never `strcpy`/`sprintf`, for any `segname`/`sectname`
  write in a fixture helper — and note that `-Wall -Wextra` catches this at
  COMPILE time on any host (a `-Wfortify-source` "will always overflow"
  diagnostic), even though the abort itself is modern-clang-only, so it is
  worth compiling every hand-written fixture helper with those flags as a
  check before trusting it.

- **A mutation test proves nothing if the rebuild silently didn't happen.**
  Mutation testing (deliberately break the code, confirm the test you're
  trusting actually fails, then revert) is this project's primary technique
  for proving a test discriminates — used throughout `tests/grow_test.c`
  (formerly `macho_grow_test.c`, before `macho_grow.h` moved to
  `src/grow.c`/`src/grow.h` and this test with it), `tests/trie_test.c`, and `tests/linkedit_test.c`'s own commit
  history. It depends
  entirely on the binary under test actually reflecting the source edit.
  On at least one host, `cmake --build` after a one-line source edit
  produced IDENTICAL results for two different mutations — because the
  edited source file and its stale `.o` ended up with the same one-second
  `mtime`, so `make`'s timestamp comparison judged the object current and
  skipped recompiling it entirely. The mutation silently never took effect;
  the test wasn't discriminating anything, it was just re-running against
  the unmodified binary. This is a strictly worse failure mode than a test
  that's wrong: it looks identical to both "the mutation was caught" and
  "the mutation was missed", so a result from a build that might have
  skipped the rebuild is not evidence either way. It only surfaced because
  two mutation runs gave contradictory results for what should have been
  independent, reproducible outcomes. FIX: when mutating for verification,
  force the rebuild and confirm it actually happened — compile the test
  directly with `cc` (as this repo's hermetic tests' own header comments
  already suggest, e.g. `trie_test.c`'s), or `touch` the source and use
  `shipyard-cmake --build --clean-first`, or otherwise check the object's mtime
  genuinely advanced past the edit. Never trust a mutation result from a
  build you did not affirmatively force.

## Known gap

`fixture.macho` was built on 10.9, so it carries **no chained fixups** and does
not exercise `patch_macho`'s conversion — the heaviest transform in the
pipeline. A second fixture from a modern toolchain should be added; 10.9's clang
cannot emit one. Until then this proves equivalence over the load-command
editing and header growth, not over the fixups conversion.
