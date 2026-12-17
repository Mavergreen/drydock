# Original Electron converter CLI

Run `sh tests/electron/cli-baseline.sh` from the repository root. It compares 13
commands with [the recorded observations](expected/cli.json). This test needs
the upstream Git objects, an absolute Node 24 executable on PATH, Apple clang,
the link frameworks listed in the script, PlistBuddy and an installed WebKit.
The observed environment was Mac OS X 10.9.5 (13F1911), x86_64, Apple LLVM
6.0 (clang-600.0.57), Node v24.24.0 and WebKit 9625.2.8.11.9.2.
Other environments are **UNVERIFIED**. The exact Node build, stack traces,
plist bytes and WebKit version are part of this particular comparison.

The script prints a new private run directory. Keep it for diagnosis or remove
it when finished. One measured run occupied 520 MiB (`du -sh "$run"`). It
contains two exports of commit `50646792971a554743669c2276d9c23ee8758b52`,
the build log, tool versions and SHA-256 digests in `environment.log`, fixture
snapshots and one `*.raw.json` per command. Raw rows include both streams,
status or signal, working directory, argv, and all output paths, modes and
file digests before and after the invocation. Read symlink entries as targets.
Each prepared invocation checks every sibling case directory, the original
sources and an outside sentinel. Only
`cases/force/Expendable.app` permits replacement. The harness runs the CLI
only. The generated apps and the inherited runtime suite have separate
qualification requirements.

To propose new observations, choose a new absolute filename outside Git
checkouts and run the capture twice. For example, from this checkout:

```sh
work=$(mktemp -d "${TMPDIR:-/tmp}/cli-review.XXXXXX")
work=$(cd "$work" && pwd -P)
TMPDIR="$work" sh tests/electron/cli-baseline.sh --capture "$work/one.json"
TMPDIR="$work" sh tests/electron/cli-baseline.sh --capture "$work/two.json"
cmp "$work/one.json" "$work/two.json"
diff -u tests/electron/expected/cli.json "$work/one.json"
```

Two independent captures produced SHA-256
`b0457e4bab09a37e4b241cabb159ef7fad3395e8e8bf3e544c81cb4d48043711`
(`shasum -a 256 "$work/one.json" "$work/two.json"`, `cmp` status 0).
The normal run printed `Matched 13 CLI cases`. Capture writes a new file
exclusively. Review the raw differences before manually changing expectations.

The normalized rows use `<RUN>` for the private root and hash each conversion
manifest after substituting that root and its recorded `convertedAt` timestamp.
The exact Node SHA-256 appears in the output inventories. For the locally built
host, each output is compared byte-for-byte by SHA-256 with that run's build.
Across the two builds, `shasum -a 256 runtime/prebuilt/electron-webkit-host`
gave `15c8e167e47a81da87f6186a9192ee318c599a55550f728b0896fc30f5c23b9a`
and `287d3502f1996edb4bdec5f63af38c6d95d767ce487ac18ebeb8213a3c7d76f8`.
The precise cause of the linker variation is **UNVERIFIED**. The raw snapshots
retain both the build-specific host digest and the unmodified manifest digest.

## Behaviors for the migration wrapper review

These measurements describe the pinned CLI on synthetic inputs. Use them to check
the planned `electron-convert` migration wrapper and document intentional
differences. The wrapper must account for the existing destination before it
permits any replacement.
The exact command, cwd, full output and status for each row are in
[expected/cli.json](expected/cli.json). Below, `$cli` is the reference
`bin/electron-convert`, `$loose` and `$packed` are the two different inputs
both named `Small Fixture.app`, and `$dest` is the indicated case's output.

| Case and command | Measured result |
| --- | --- |
| Pristine export, `"$cli" --help` | Exit 1, stderr `vendor/node missing — run build/vendor-node.sh`. The prepared export printed usage on stdout and exited 0. |
| `"$cli" analyze "$loose"` and `"$cli" analyze "$packed"` | Both exited 0. Their identical main.js contains BrowserWindow only in a comment. The loose report had empty apiHits and entry app/main.js. The ASAR report had BrowserWindow count 1 and entry app.asar/main.js. |
| `"$cli" convert "$packed" -o "$dest"` | Exit 0, `extracted app.asar -> app.asar/ (2 files)`. The output linked Resources/app to app.asar, copied the fixture Node, lowered LSMinimumSystemVersion from 12.0 to 10.9, added the .webkit bundle identifier suffix and recorded the builder's WebKit version. |
| In an empty cwd, `"$cli" convert "$loose"`, then `"$cli" convert "$packed"` | First wrote `$PWD/Small Fixture.app`, exit 0. Second emitted an `output already exists` stack trace, exit 1. All prior bytes and modes matched. |
| From the loose source's parent, `"$cli" convert "$loose"` | Exit 0, wrote `Small Fixture 2.app` when the source and the file `Small Fixture 1.app` occupied the first two names. Both remained intact. |
| `"$cli" convert "$loose" -o "$dest"`, where the destination contains original.txt | Exit 1, `output already exists: … (pass --force)` and a Node stack trace. The marker was intact. |
| `"$cli" convert "$loose" -o "$dest" --force` in a separate expendable case | Exit 0, `wrote …/Expendable.app`. The pre-existing original.txt disappeared. |
| `"$cli" convert "$empty"` on a zero-byte ASAR | Exit 1, `RangeError [ERR_BUFFER_OUT_OF_BOUNDS]: Attempt to access memory outside buffer bounds` on stderr. The working directory remained empty. |
