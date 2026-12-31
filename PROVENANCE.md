# Provenance

This repo was extracted from
[Wowfunhappy/Mavericks-Porting-Resources](https://github.com/Wowfunhappy/Mavericks-Porting-Resources),
keeping the original commits rather than squashing them, so authorship and dates
survive: the tools' `Initial commit` (2026-04-19) and everything else of
Wowfunhappy's is his, under his name, at its original date.

Extracted with `git filter-branch --prune-empty --index-filter` over these paths:

```
patch_macho.c   change_dylib.c        change_dylib_test.sh
macho_grow.h    macho_grow_test.c
fix_macho.c     add_version_min.c
rename_segment.c  retag_swift_classes.c
```

Nothing was re-authored. Later work by Amitai Schleier (and Claude, credited in
trailers) sits on top as ordinary commits.

## Extracted from a branch, not from master

The source was `macho-grow-verify-invariant` rather than `master`, so the history
arrives current: it already contains the prove-it-or-refuse work — the refusal
for structures we could not re-base, re-basers for the export trie,
`LC_DATA_IN_CODE` and `__TEXT,__unwind_info`, the load-command classifier, and
`mg_verify` / `mg_plausible`. Extracting from `master` would have started this
repo nine commits behind and required re-applying them.

That work is also open upstream as PRs #11 and #12. They are deliberately left
open: `mavericksforever.com/claude/install.sh` still builds `patch_macho`,
`change_dylib` and `add_version_min` from `Mavericks-Porting-Resources`, so
until Wowfunhappy adopts this repo his artifacts keep the defect #11 fixes.
Merging there or consuming this repo is his call.

## Licensing — settled 2026-09-08

An earlier extraction of these tools recorded this as an open question, since
`Mavericks-Porting-Resources` carries no LICENSE file and its contents were
therefore all-rights-reserved by default. That is now resolved: in
[issue #4](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/issues/4)
Wowfunhappy stated that anything original in that repository is public domain /
CC0 / WTFPL, that code from other projects keeps its own licence, and that he
will grant written consent for another licence on request.

See `LICENSE`, which records that and the one third-party acknowledgement
(LIEF / llvm-objcopy, for technique and a factual field enumeration, not code).

## Earlier extraction

A first extraction lives at `~/Documents/code/trees/mavericks-machotools`
(2026-08-14, 7 commits, local only, never pushed). It predates the naming
convention — the family prefixes checkouts, not repos, so the local directory is
`mavericks-macho-tools` and the remote is `macho-tools` — and it is missing
`change_dylib_test.sh`, `rename_segment.c` and `retag_swift_classes.c`. Its two
branches, `change-dylib-insert-renumber` and `macho-grow-init-offsets`, have both
since merged upstream as PRs #6 and #5.

The two share the root commit `6cb8675` but diverge above it, because they
filtered different path sets from different branches. This repo supersedes it;
the older one can be deleted once nothing is left to salvage from it.

## Objective-C analyzer, imported from shipyard

The Objective-C analyzer (`src/objc/`, `tools/objc-*`, `reference/objc/`, the
`scripts/objc-*` helpers and `tests/objc/`) was copied byte for byte from
shipyard at four commits: 28956af,
4f5049e, c49959c and c56de8a. The last two are the "step 0" on shipyard main:
c49959c, the receipt tool running on Linux, and c56de8a, which gives the receipt
its own clang pin, `components/objc-receipt-clang` (22.1.8-mavericks.16).

The history stays in shipyard (same owner), so nothing was replayed here.
`tests/objc/IMPORTED.sha256` holds the hashes taken in the shipyard checkout,
and `tests/objc/import_identity_test.sh` checks the copies against them.
`components/objc-receipt-clang/{version,linux-sha256}` were copied byte for byte from c56de8a.

## Vendored trees

`vendor/puff` is zlib v1.3.1's `contrib/puff/puff.c` and `puff.h` (Mark Adler;
the zlib licence, stated in the header of each file), and `vendor/utf8proc` is
utf8proc v2.10.0's `utf8proc.c`, `utf8proc.h`, `utf8proc_data.c` and
`LICENSE.md` (the MIT licence, with the Unicode data's licence, in
`LICENSE.md`). `vendor/bzip2` is unmodified bzip2 1.0.8 (Julian R. Seward;
BSD-style licence in `vendor/bzip2/LICENSE`, tarball SHA-256
`ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269`), containing
only the library headers and C sources (`bzlib.h`, `bzlib_private.h`,
`blocksort.c`, `bzlib.c`, `compress.c`, `crctable.c`, `decompress.c`,
`huffman.c`, `randtable.c`), compiled with `-DBZ_NO_STDIO` into static library
`drydock_bzip2` and installed with `LICENSE-bzip2`. Both `puff` and `utf8proc`
are unmodified, compiled into `drydockcore`, and written only by
`scripts/update-vendored.sh`; `components/*/version` pins each commit
and the hash of its files.

## Electron-Converter reference

The Electron-Converter reference comes from
<https://github.com/Wowfunhappy/Electron-Converter.git>. The initial commit
is `a8c8bfc4359d3e0cdc9b4286b57ab7989351eee1`. The pin is
`50646792971a554743669c2276d9c23ee8758b52`. The local import merge
`0398da60e502e5a054a0893645eba29d8f90ea36` has the destination base
`d991a20f903154f08a7ab7c62d6e1e34e3f6259b` as its first parent and the original pin
as its second. Its `electron/upstream` subtree is the complete pinned tree,
`b551fbd385b2310ad07b936ff70ae5640b9bec59`. The original commits preserve
upstream authorship and dates. The upstream public-domain dedication and
warranty disclaimer are in `electron/upstream/LICENSE`.

Drydock owns `bin/`, `src/` and `tools/`, including the auxiliary framework
stub generator. Recaulk owns `runtime/` and the inherited behavioral `tests/`.
Each retains the pinned `.gitignore`, `LICENSE`, `README.md` and `docs/` under
the import prefix. The split is a test-only reference for future parity work.

From the root of a full clone containing the import merge, run:

```sh
sh tests/electron/provenance.sh
sh tests/electron/export-reference.sh "/absolute/path/to/new reference"
```

The exporter requires a new directory name under an existing parent. It reads
the pin from Git, extracts its archive, and checks the complete Git tree using
a fresh index. A successful export prints the tree ID above. If extraction or
verification fails after directory creation, choose a fresh name for the retry.
A checkout missing the pin requires a full clone containing the import.
Reconstruction does not run the converter or the inherited suite.

The provenance test verifies the merge parents, ancestry, imported tree and
license, and compares each retained path, blob and Git mode at HEAD, and that
`DIGEST` in `components/electron-converter/version` is the pin.
`electron/upstream` is a vendored tree (`INGREDIENTS.md`, `vendored:`): its
files are never edited. That file pins `DIGEST` and `TREE_SHA256`,
`sh scripts/update-vendored.sh electron-converter` is the only writer, and
`tests/vendored-trees.sh` checks the hash in the suite. Adaptations live outside
it. Keep the historical merge and full-reference checks tied to the original IDs.

Drydock retains 14 upstream files. On the verification host,
`git ls-files electron/upstream | wc -l` returned `14`.
`rg -i 'electron/upstream|tests/electron' CMakeLists.txt cmake packaging Makefile`
returned no matches (status 1). Drydock's CMake install rules select named
targets and directories, and CTest registers tests by name. Configuring the
local contributor build with `cmake -S . -B "$build" -DDRYDOCK_STANDALONE=rewrite`
then running `ctest --test-dir "$build" -N` listed only `standalone_rewrite`.
The generated `CTestTestfile.cmake` and `cmake_install.cmake` likewise had no
matches for the Electron paths. The existing documentation payload includes
this file: `rg -n 'PROVENANCE.md' packaging/{build-linux,merge-tree}.sh`
matched the two copies into `share/doc/drydock/`.

These selector checks were run on Mac OS X 10.9.5 with Git 2.56.1. Packaging
and installation were not run for this source-only split.

## Wowfunhappy's patch manifests

`tests/patch/manifests/` holds 21 `drydock-patch` manifests, one per target. Each is one of Wowfunhappy's
patches, transcribed into the manifest format: the offsets and patch bytes, resolved against Apple's
stock 13F1911 file; the SHA-256 of his patched file as `result`; the stock file's SHA-256 as `base`; and
a `source` line crediting him and the terms he gave it under.

Four of them, CarbonCore, ColorSync, CoreGraphics and libJBIG2, do one thing his patches do not. His keep
Apple's code signature, which no longer matches, and 10.9 kills loginwindow and other system processes for
it (`docs/codesign-order.md`). The last group in each of the four is ours: it drops the signature's load
command, in the form his other 17 patches use. So `result` in those four is not the SHA-256 of his file;
that hash is in the manifest's opening comment. A Mac already carrying one of his four files matches
neither hash, and `drydock-patch` refuses it until Apple's file is put back: from a copy, or by `remove`
with the manifest as it was before this group was added.

The manifests are Wowfunhappy's patches, given to us under CC0 on 2026-12-25, as he gave
Mavericks-Porting-Resources
([issue #4](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/issues/4)). That covers each
patch's file, offsets and before and after bytes, the checksums and CVE lists, and credit to him. Nothing
else of his is committed: no prose and no script text.

No Apple files are committed. Each hunk carries the original bytes it replaces (`verify` and `remove`
need them) and the bytes that replace them, about 17 KB of Apple's bytes across the 21 manifests. The
originals the checks read are Apple's files, cached outside the repo: from the 10.9.5
Combo and Security Update 2016-004 packages, and, for StreamingZip and ColorSync, which neither
carries, from `Packages/BaseSystemBinaries.pkg` inside Apple's 10.9.5 (13F34) InstallESD.dmg, as
`longboat media fetch 10.9` downloads and checks it. Each package and the image are pinned by SHA-256 in
`tests/patch/apple-packages.txt`. Each of the two originals from that package has the same SHA-256 as the
file on a stock 13F1911 system. For ColorSync, that package's own BOM records a CRC that does not match
the file in its payload; the payload is what is installed, and it is the manifest's `base`.
