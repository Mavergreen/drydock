# Drydock

Source code can often be adjusted to build and run on Mavericks.
When all you have is a binary executable, there's Drydock.

## Build the rewriter locally

For a native macOS development build, use CMake and CTest 3.16 or later
with the Apple command line tools. Start with a fresh build directory.
The rewriter and its eight compatibility wrappers build offline without
Shipyard. Keep the installed `bin` and `share` directories together when
moving the tools so `loads` can find the Mavericks floor table.

```sh
make
make test
out/bin/drydock-macho-rewrite --capabilities
make clean
```

Run `make` to stage the tools under `out/` and `make test` to check a
relocated installation. Reserve `obj/` and `out/` for the build.
`make clean` removes both. For a custom build directory use CMake directly:

```sh
cmake -S . -B build-native -DDRYDOCK_STANDALONE=rewrite
cmake --build build-native
(cd build-native && ctest -L standalone --output-on-failure)
cmake --install build-native --prefix "$PWD/build-native/stage"
build-native/stage/bin/drydock-macho-rewrite --capabilities
```

The test uses Apple clang and otool to build and inspect an x86_64 Mach-O
without executing the fixture. Run `sh tests/standalone.sh rewrite` to
repeat the build with Shipyard discovery disabled and check that unsupported
modes and updater requests fail.

On Mac OS X 10.9.5, `sh tests/standalone.sh rewrite` printed
`PASS: standalone.sh` with Apple LLVM 6.0, system headers and CMake 4.5.0.
Earlier compilers and SDKs, CMake 3.16 and modern macOS are UNVERIFIED.

Leave `DRYDOCK_STANDALONE` unset for the family presets, release compatibility
checks, Linux build, updater and full suite. Use the family build or a release
for `drydock-codesign`, `drydock-electron`, `drydock-objc`, `drydock-patch`, `drydock-resources`, `drydock-verdict` and `drydock-xcode`. Full offline
builds still need local validation of pinned Jansson, clang22 and reference
inputs. For example, running `sh scripts/objc-reference-set.sh verify reference/objc`
in the checkout without staging Shipyard scripts exited 1 with
`scripts/sdk-pins.sh: No such file or directory`.

## How to use

See manual pages for fuller reference.

### Make a binary launch

1. Write the needed Mach-O changes, one per line, into a file:

```sh
cat >fixes <<EOF
minos         at-most  10.9
load-command  delete   codesig
dylib         replace  /usr/lib/libc++.1.dylib  @loader_path/../c++.1.dylib
EOF
```

2. Write a fixed copy of the binary:

```sh
drydock-macho-rewrite MyApp MyApp-mavericks < fixes
```

3. Run `./MyApp-mavericks` on 10.9.

`drydock-macho-rewrite` incorporates functionality (and sometimes code) from a variety of tools. To aid migration, compatibility wrappers are available:

* `add_version_min`       ([original](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/blob/master/add_version_min.c))
* `bake-mavericks-shim`   ([original](https://forums.macrumors.com/threads/tailscale-for-mavericks.2489200/?post=34788880#post-34788880))
* `change_dylib`          ([original](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/blob/master/change_dylib.c))
* `fix_macho`             ([original](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/blob/master/fix_macho.c))
* `insert_dylib`          ([original](https://github.com/Wowfunhappy/insert_dylib))
* `patch_macho`           ([original](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/blob/master/patch_macho.c))
* `rename_segment`        ([original](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/blob/master/rename_segment.c))
* `retag_swift_classes`   ([original](https://github.com/Wowfunhappy/Mavericks-Porting-Resources/blob/master/retag_swift_classes.c))

(The wrappers will probably go away at some point, so take their guidance and change your call sites.)

### Fix a C++ program's allocator on 10.9

A program with its own `operator new` and `operator delete` crashes on 10.9 unless it announces them.

1. See what it hasn't announced:

```sh
drydock-macho-rewrite weak-defs MyApp
```

2. Add the `weak-def announce` line it prints to `fixes`, and write the fixed copy as above.
   If a universal binary's slices differ, it prints an `arch` block for each; run each block as its own script.

### Check a product has one C++ runtime

Shipyard's conformance check runs `drydock-macho-rewrite cxx-runtimes` on each product it builds. It fails (exit 1) when one process would load two C++ ABI runtimes: say, a bundled libc++abi beside the system's, or one linked statically into the program. Run it yourself on an app or a directory:

```sh
drydock-macho-rewrite cxx-runtimes MyApp.app
```

### Backport nibs

Modern Xcode saves nibs in a format 10.9 can't read.

1. See what's wrong:

```sh
drydock-resources check MyApp.app
```

2. Convert the nibs:

```sh
drydock-resources convert MyApp.app
```

### Find failing Objective-C calls

1. Analyze the app:

```sh
drydock-objc analyze --artifact MyApp.app/Contents/MacOS/MyApp --root MyApp.app --report report.json
```

2. Open `report.json`. Each call gets one verdict:

| Verdict | Meaning | Action |
|---|---|---|
| `floor-supported` | Works on 10.9 | None |
| `guarded` or `provided` | 10.9 lacks it, but the app checks first or ships it | None |
| `unresolved` | Drydock can't tell | Check by hand |
| `unsupported` | Fails on 10.9 | Fix this |

### Ask whether an app is ready to try on 10.9

`drydock-verdict MyApp.app` prints `MyApp.app: ready to try`, or every blocker it finds with a remedy; `--report verdict.json` writes them as canonical JSON.

### Check an Electron app for conversion

`drydock-electron analyze --report electron.json MyElectron.app` identifies its Electron runtime, app payload, native code, and conversion problems without running or changing the app. Unpack an archive first. `--replace PATH=FILE` judges a rebuilt Mach-O at its place in the converted app and records both digests; it does not install the file. To inspect static Electron uses, pass `--oxc-gate /path/to/drydock-oxc-gate` with a trusted local build from the same revision. Without that option the report keeps the source count alone. Pass `--mode strict` to return 1 after writing the same results when blockers remain. This version always leaves JavaScript coverage open, so every completed strict inspection returns 1. Static results include unresolved uses and inventory candidates. They never establish complete coverage or permission to convert. See `man drydock-electron`.

### Sign a file, or check its signature

`drydock-codesign sign --identifier org.example.app INPUT OUTPUT` writes a copy whose x86_64 and arm64 slices are signed ad hoc, with the same bytes on every host and, for x86_64, a signature that 10.9 enforces. macOS 26's `codesign` accepts both, and an Apple Silicon Mac runs the arm64 ones; the x86_64 ones have not been run there. Do it after every other change.

`drydock-codesign verify FILE` says on any host, for each 64-bit slice, how it is signed and whether the signature matches the file: `valid`, `stale (page 2)` or `malformed`, with the reason. It also says when 10.9 wouldn't enforce the signature. It doesn't check a certificate, Info.plist or a bundle's other files. See `man drydock-codesign`.

### Patch a Mavericks system file from a manifest

`drydock-patch --root DIR apply MANIFEST...` applies same-size byte patches to Apple system Mach-O files, checking each file's SHA-256 before and after, and `remove` takes them back out. `status` says whether each target is at its base, patched, or neither; `verify` checks everything and writes nothing. Run it against a staged tree with `--root`, never a live system; each manifest is a test fixture, and only the tool is installed. See `man drydock-patch`.

### List what an Xcode project builds

Name the targets, and Drydock reads each one's Sources, Headers and Resources build phases from the project file:

```sh
drydock-xcode inputs --project MyApp.xcodeproj --target MyApp --output inputs.json
```

To write them as CMake `set()` lists instead, run it from the project's directory:

```sh
drydock-xcode export -t MyApp sexport MyApp.xcodeproj
```

Both refuse a project they can't read exactly, and say what they stopped at.

### Resolve an Xcode project's build settings

Drydock also works out a target's build settings as Xcode 27.2 does, without Xcode: `settings` prints them as `xcodebuild -showBuildSettings` would, `flags` prints the clang arguments they give one language, `hmap` writes the header maps those arguments name, `hmap-dump` prints one, and `describe` gives a target's files, settings and arguments, each with where it came from, as one JSON document. Each refuses what Xcode's own output doesn't show it how to handle, naming the setting and where it was set; `man drydock-xcode` has the rules.

```sh
drydock-xcode describe --build-dir "$PWD/build" --sdk-path "$(xcrun --show-sdk-path)" --target MyApp MyApp.xcodeproj
```
