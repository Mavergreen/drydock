# Build ingredients

Everything baked into the shipped artifacts, and how a change to it reaches a
release. An *ingredient* is an input to the product; the *own upstream* is the
thing this repo exists to port.

This repo is unusual in the family: **it is its own upstream.** The six tools are
not a port of somebody else's project — they were written for this problem, and
`Mavericks-Porting-Resources` is where they lived before, not what they track.

| Ingredient | Pinned in | Renovate | On a bump |
|---|---|---|---|
| the six tools' C sources (own upstream) | this repo; the version is derived (`## Versioning`) | **untrackable** — nothing external releases them; they are this repo | committed notes and `kind` under `release-notes/<tag>/`, then a dispatch of `release.yml` with `release=true`, cuts the release as that tag |
| MacOSX10.9 SDK (x86_64) and MacOSX11.3 SDK (arm64), CMake helpers, compat guard, test runner; on Linux, the 10.9 SDK's `mach-o/` and `mach/` headers the Linux build compiles against | `Mavergreen/shipyard@v1` | ✅ github-actions manager tracks the tag | `@v1` is a *moving* tag: content changes without the pin changing, so nothing auto-repackages |
| Sparkle 1.27.3, in the updater | shipyard's `fetch_sparkle_framework.sh`, pinned by hash there | **untrackable** here: shipyard owns that pin | follows shipyard |
| Linux build image: ubuntu 26.04's gcc, glibc and CMake (build the Linux archive) | `release.yml`'s `linux` job `container:`, `ubuntu:26.04` pinned by digest; `build-info-linux-x86_64.txt` records `build-image`, `build-cc`, `build-libc` and `build-cmake` | ✅ Renovate's github-actions manager tracks the image and its digest | a new image rebuilds and retests the archive; it ships with the next dispatched release. The executable must ask for no x86 ISA level above `x86-64-baseline` (the job builds with `-march=x86-64` and fails on anything higher, as the GitHub runner image's own toolchain gave: `x86-64-v3`, which needs AVX2), and needs a glibc at least as new as the newest `GLIBC_` symbol version it references (2.34 as of 0.3.0); build-info records both as `isa-needed` and `glibc-needed` |
| clang22 22.1.8-mavericks.16's `clang-c` headers, which `drydock-objc receipt` compiles against (nothing of clang22 ships; receipt loads the libclang it is told to at run time; on Linux that libclang, shipped in the archive from .16, needs glibc 2.35 or newer) | `components/objc-receipt-clang/version`, plus `linux-sha256` beside it for the Linux archive | ✅ a custom manager in `.github/renovate.json` tracks `Mavergreen/clang-22` | a bump rebuilds `drydock-objc`; Renovate cannot write `linux-sha256`, so the pins bot writes it on the bump's branch; it ships with the next dispatched release |
| Jansson 2.15.1, the JSON parser compiled into `drydock-objc` (fetched at configure time as GitHub's tarball of the pinned commit, never vendored; its MIT licence ships as `share/doc/drydock/LICENSE-jansson`) | `components/jansson/version`: `REPO`, `REF`, `DIGEST` and the tarball's `SHA256` | ✅ a `git-refs` custom manager in `.github/renovate.json` moves `REF` and `DIGEST` together; `.github/workflows/pins-bot.yml` writes `SHA256` on the bump's branch | a bump changes the analyzer id (the pin is one of its inputs) and rebuilds `drydock-objc`; it ships with the next dispatched release |
| Longboat (CI only: `release.yml`'s `on-mavericks` installs it in the 10.9 guest and runs `longboat sdk install 10.9`, because the clang22 pkg requires its sdk109; nothing of it ships) | `components/longboat/version` | ✅ a custom manager in `.github/renovate.json` tracks `Mavergreen/longboat` | no release: nothing shipped changes |
| Make (CI only: `release.yml`'s `on-mavericks` installs it in the 10.9 guest, because the guest has no Command Line Tools and so no make; nothing of it ships) | `components/make/version` | ✅ a custom manager in `.github/renovate.json` tracks `Mavergreen/make` | no release: nothing shipped changes |
| MacPorts' `libMacportsLegacySupport.a` (CI only: `on-mavericks` unpacks `macports-legacy-support-<version>.pkg`, a `Mavergreen/recaulk` release from before it became Recaulk, in the 10.9 guest and points `LEGACYSUPPORT_A` at it for `legacysupport_rename_test`; nothing of it ships) | `components/macports-legacy-support/version` (`1.5.2-mavericks.6`) | ❌ **untrackable**: retired product line; no current Mavergreen release publishes the un-renamed archive (recaulk builds the same upstream v1.5.2 internally). Reconsider when recaulk's components/macports-legacy-support REF leaves v1.5.2 or recaulk publishes the archive | no release: nothing shipped changes |
| macFUSE 5.5.0's `macfuse-5.5.0-debug.tbz`, from `macfuse/macfuse`'s GitHub release (CI only: `release.yml`'s `modern-smoke` and `linux` jobs fetch it, verify it with `shasum -a 256 -c`, cache it by its pin, and point `MACFUSE_DEBUG_TBZ` at it for `macfuse_golden_test`, which runs `vnodeop replace` on its x86_64 kext; nothing of it ships, and nothing from it is executed) | `components/macfuse-debug/version` (`5.5.0`) and `components/macfuse-debug/sha256` | ❌ **untrackable**, by design: the test's golden sha256 is the output for exactly these bytes, so a newer macFUSE would fail it rather than test it. Reconsider when a newer kext needs `vnodeop replace` and has its own golden | no release: nothing shipped changes |
| Electron-Converter, the upstream reference for future Electron parity work; vendored at `electron/upstream` and read only by `tests/electron/`, so no shipped byte comes from it | `components/electron-converter/version` (`REPO`, `DIGEST`, and `TREE_SHA256` of the vendored files) | **untrackable** — a newer upstream changes the reference parity is measured against, so it is adopted only with parity work, by `sh scripts/update-vendored.sh electron-converter` | `tests/vendored-trees.sh` fails until `TREE_SHA256` matches the tree |
| Recaulk's Electron interface content (`I = 1, C = 0`), which ships in `share/drydock/electron/reference`: the content's files, what each Node release exports, and `hfs-names.json`, whose tables of name folding are from two files of Apple's xnu-2422.115.4, `UCStringCompareData.h` and `vfs_utfconvdata.h`: "Copyright (c) 1997-2005 Apple Computer, Inc., under the Apple Public Source License Version 2.0, http://www.opensource.apple.com/apsl/" | `components/electron-content/version` (`COMMIT` of `Mavergreen/recaulk`, and `SHA256` of `content.json`); `src/electron/content_digests.h` has every file's SHA-256 | **untrackable** — the interface is frozen between the two projects, so a new `C` is adopted by decision, with `sh scripts/update-electron-content.sh RECAULK_CHECKOUT COMMIT` | `electron_content_pin_test` fails until the files, the pin and the digests agree; it ships with the next dispatched release |
| Wowfunhappy's Aqua WebKit, whose measured facts are `reference/objc-overlays/aqua-webkit-<version>/`, which ships in `share/drydock/objc/overlays`; no byte of it ships, and only a regeneration on 10.9 fetches it | `components/aquawebkit/version` (`VERSION`, and `SHA256` of `Aqua.WebKit.dmg`); `tests/data/component-inputs.tsv` has its URL | ✅ shipyard's preset tracks `Wowfunhappy/WebKit` (github-releases); its bump moves `VERSION` alone, so `objc_overlay_pin` fails on the bump's pull request until `SHA256`, the recipe and the overlay are the new release's | regenerate on 10.9 with `scripts/objc-reference-set.sh overlay` and, in the bump, replace the old release's recipe, prelude and overlay directory with the new ones: `objc_overlay_pin` refuses any overlay but the pinned one; it ships with the next dispatched release |
| `tests/fixture.macho` + `tests/EXPECTED` | committed | **untrackable** — a characterization reference, deliberately frozen | never bumped by a bot; changing it is a deliberate commit that says why |

Not ingredients: `CMakeLists.txt`, the test scripts and the workflows are this
repo's own recipe. A change there is a repackage you cut deliberately. So is
`linux/include/`: this repo's own stand-ins, for the Linux build only, for the
Apple headers the SDK's `mach-o/` and `mach/` headers include and for the three
Apple APIs `src/` calls (`CC_SHA256`, `OSSwapInt32`, and the extended-attribute
calls' Apple argument lists).

## Versioning

- semver

## Trust

- trust: none: VM tooling; only the shared updater and system curl fetch

## Conformance deviations

`check-artifact-conformance.sh`'s `scheme` check is repo-wide, not per-artifact, so it is declared
unscoped (`- scheme: <reason>`), the same way `mavericks-shipyard`'s own self-upstream deviation is:

- scheme: this repo is its own upstream (no external thing to repackage), so it versions itself directly as semver vX.Y.Z per the self-upstream rule (tag `v0.8.2` for version `0.8.2`), and there is no -mavericks.N axis to carry. The reason for semver over a date: users write scripts in Drydock's language; a major version says when those may break, which a date cannot.
- arm64:*/bin/drydock-codesign: developers on Apple Silicon Macs use `drydock-codesign` to sign Mavericks binaries and check their signatures, so it needs a native arm64 slice. `modern-smoke` installs the run's pkg on Apple Silicon and runs it bare with every installed tool; `apple_silicon_signing_test` there asks `codesign` and the kernel about what it signs; of its ctest entries, `codesig_test` and `codesign_cli_test` run on Linux and in the 10.9 guest, and `codesig_sweep_test`, whose oracle is 10.9's `codesign`, and `codesig_host_test`, which runs what it signs, only in the guest.
- arm64:*/bin/drydock-electron: developers on Apple Silicon Macs ask `drydock-electron` whether an Electron app can be converted for Mavericks, so it needs a native arm64 slice. `modern-smoke` installs the run's pkg on Apple Silicon, runs it bare with every installed tool, and runs the suite, `electron_analyze_test` among it, natively against the installed arm64 tool.
- arm64:*/bin/drydock-objc: shipyard's compat guard runs `drydock-objc` in product CI on Apple Silicon (macos-26) runners, and developers on Apple Silicon Macs run it to investigate Mavericks artifacts; both need a native arm64 slice. The slice is built on Linux by `release.yml`'s `build` job, and exercised and accepted by its `modern-smoke` job (family check 37), which installs the run's pkg on Apple Silicon and runs the suite, the `objc_` ctest entries among them, natively against the installed arm64 tools.
- arm64:*/bin/drydock-macho-rewrite: product builds and developers on Apple Silicon Macs run `drydock-macho-rewrite` and its wrappers to edit Mavericks binaries, so it needs a native arm64 slice. `modern-smoke` runs the suite, `apple_silicon_signing_test`, `chained-fixups.sh`, `characterize.sh` and equivalence's macos-arm64 outputs natively against the installed arm64 tool.
- arm64:*/bin/drydock-patch: developers on Apple Silicon Macs use `drydock-patch` to produce and test Mavericks patch sets, so it needs a native arm64 slice. `modern-smoke` installs the run's pkg on Apple Silicon and runs it bare with every installed tool; of its `patch_` ctest entries, the engine's and the table's run on Linux and in the 10.9 guest; `patch_equivalence_test` runs in the 10.9 guest on copies of the guest's own files and is skipped on Linux; none is macOS-only, so `modern-smoke` runs none of them. All of them run locally on arm64, given their inputs.
- arm64:*/bin/drydock-resources: products convert their nibs and storyboards for 10.9 with `drydock-resources`, on developers' Apple Silicon Macs as well as in CI, so it needs a native arm64 slice. `modern-smoke` runs the suite, the `resources_` ctest entries among them, natively against the installed arm64 tool.
- arm64:*/bin/drydock-verdict: products and shipyard will run `drydock-verdict` on Apple Silicon CI runners and developers' Macs to judge artifacts before shipping them (milestone 2 adds the verdict to this binary), so it needs a native arm64 slice. `modern-smoke` installs the run's pkg on Apple Silicon, runs it bare with every installed tool, codesign-verifies its arm64 slice, and runs the macOS-only suite, `verdict_walk_gmalloc` among it, natively against the installed arm64 tool.
- arm64:*/bin/drydock-xcode: shipyard reads products' Xcode projects with `drydock-xcode` at configure time, on Apple Silicon CI runners and developers' Macs as well as on Linux, so it needs a native arm64 slice. `modern-smoke` runs the suite, the `xcode_` ctest entries among them, natively against the installed arm64 tool.
- macos-runner:release.yml:modern-smoke: it installs the Linux-built pkg on Apple Silicon, runs every installed tool and the standalone archive's, runs the suite on the installed arm64 tools, then `apple_silicon_signing_test`, `chained-fixups.sh`, `macfuse_golden_test.sh`, `characterize.sh check` and equivalence's macos-arm64 outputs, on publishing runs only; arm64 Mach-O runs only on Apple Silicon macOS. Exit: none while `drydock-objc` ships an arm64 slice (check 37 puts this job on a macos-* runner).
- macos-long:release.yml:modern-smoke: it runs the whole suite natively on the installed arm64 tools, then `apple_silicon_signing_test`, `chained-fixups.sh`, `macfuse_golden_test.sh`, `characterize.sh check` and equivalence's macos-arm64 outputs; the last five publishing runs (2026-12-06 to 2026-12-13) took 21 to 35 minutes, so 35 would fail a normal run. Its timeout is 45. It runs on publishing runs only. Exit: when the suite's arm64 run fits in 35 minutes with margin (splitting the suite, or running only the arm64-specific entries natively).
- macos-runner:apple-silicon-signing.yml:sign: only macOS on Apple Silicon can say whether its `codesign` and its kernel accept the arm64 signatures `drydock-codesign sign` writes, and `modern-smoke` asks only on publishing runs. The job builds the signer natively and runs `apple_silicon_signing_test`, `codesig_test` and `codesign_cli_test`, only by dispatch, never on push. Exit: when `modern-smoke`, or another job before publishing, judges the signer on every change to it.
- macos-runner:nib-fixtures.yml:compile: `ibtool` exists only in Xcode, which runs only on macOS, and the fixtures must come from a current Xcode to be NIBArchive nibs. The job runs on the pinned `xcode-27` runner image (macOS 27) with its newest non-beta Xcode, and only by dispatch, never on push. Exit: the compiled fixtures and their digests (`tests/resources/fixtures/MANIFEST.tsv`, which records the exact Xcode version and build) are committed, so no test ever needs macOS for them; re-dispatch only when a fixture XIB, or the pinned runner image or its Xcode, changes.
- macos-runner:xcode-settings-goldens.yml:capture: `xcodebuild` exists only in Xcode, which runs only on macOS, and the Xcode project reader's settings, compile-line and header-map goldens must be what Xcode itself says. The job runs `scripts/xcode-goldens.sh --settings` on the pinned `xcode-27` runner image (macOS 27) with its newest non-beta Xcode, and only by dispatch, never on push. Exit: the goldens, `CATALOG.txt` and the Xcode version and build in `tests/xcode/fixtures/TOOLS` are committed, so no test ever needs macOS or Xcode for them; re-dispatch only when a fixture holding a `capture.txt`, or the pinned runner image or its Xcode, changes.
- on-target:updater: `on-mavericks` installs the pkg in the 10.9 guest and runs every tool in its `bin/`, but not `drydock-updater.app`: a GUI app with no non-GUI mode, so nothing there can run it and see it answer, and its x86_64 slice goes unexercised in CI. Reconsider when shipyard's updater gains a headless probe.
- vendored:vendor/puff: puff: zlib v1.3.1's contrib/puff/puff.c and puff.h are vendored unmodified, so inflate needs no zlib and no network; scripts/update-vendored.sh is their only writer and components/puff/version pins their TREE_SHA256
- vendored:vendor/utf8proc: utf8proc: utf8proc v2.10.0's utf8proc.c, utf8proc.h, utf8proc_data.c and LICENSE.md are vendored unmodified, so Unicode NFC needs no libutf8proc and no network; scripts/update-vendored.sh is their only writer and components/utf8proc/version pins their TREE_SHA256
- vendored:electron/upstream: electron-converter: Electron-Converter's pinned commit, Drydock's retained paths of it (`.gitignore LICENSE README.md docs bin src tools`), committed unmodified as the reference for future parity work; scripts/update-vendored.sh is its only writer and components/electron-converter/version pins its TREE_SHA256
- self-upstream-exclude:electron/upstream/**: the vendored Electron-Converter reference, read only by tests; not in the pkg. Revisit when Electron support ships from it

## Why there is no Renovate customManager for the own upstream

Every other repo in the family points a customManager at `UPSTREAM_VERSION` so a
new upstream release opens a bump PR that, once green, cuts a release. There is
nothing to point one at here: no external project publishes these tools, so
there is no datasource that could observe a new version. The pin moves when a
human decides it has, which is the honest arrangement rather than a missing one.

That is also why a release is published by **workflow_dispatch** rather than
auto-cut-on-main: with no upstream bump to trigger it, a release is always a
deliberate act. The tag is derived by shipyard's `release-version.sh`, the step
`release-notes/<tag>/kind` names from the newest `vX.Y.Z` tag, and created by the
publish; every job builds at that version, so a tag can never disagree with the
version the binaries report. `UPSTREAM_VERSION` stays because the family gate
requires a committed version file, and a build outside a release run reports it;
no release reads or bumps it.

## Why `tests/EXPECTED` is an ingredient

It is the digest of what the whole pipeline produces from `tests/fixture.macho`,
**recorded from a native build on real 10.9 hardware**. CI has no 10.9 runner, so
every build there is a cross-build; comparing its output against that digest is
what makes "cross ≡ native" checkable. Treating it as an ingredient is the point:
it must change only when someone means it to.

## Upstream release notes

No upstream release notes: Drydock is its own upstream (original Mavergreen code), so
there are no someone-else's notes for a release to link.

## Contributor build

- standalone-build: make
