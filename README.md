# Drydock

Source code can often be adjusted to build and run on Mavericks.
When all you have is a binary executable, there's Drydock.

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
