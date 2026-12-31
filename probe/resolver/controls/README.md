# Inert Piece 3 resolver controls

Private local inputs only. Run `python3 -B verify.py` here to check pinned bytes, the relative symlink and missing-target controls. The verifier does not execute JavaScript or start Electron. These files have **no measured historical Electron outcome**. They are a reproducible source tree for a later, separately authorized probe; packaging into a valid ASAR and an observation runner are not present.

For a case-folding control, `verify.py` checks that the lowercase spelling is absent as an exact directory entry. It does not assert that opening that spelling fails on every filesystem.

Use one target at a time with an explicit version, mode, package layout and filesystem condition. The future observer must record both resolved path/URL and load/execution result, with a missing-target negative control. A promise resolving, or a URL returned by a resolver, is not enough by itself to show which retained bytes executed.

| First control pair | Source/target inputs | Missing measurement |
| --- | --- | --- |
| CJS exact versus extensionless and missing | `modules/exact.cjs`, `modules/noext.js`, absent `modules/missing.js` | Genuine Electron version-specific `require.resolve` and `require` result. |
| ESM exact versus extensionless and missing | `modules/exact.mjs`, `modules/noext.js`, absent `modules/missing.js` | Genuine Electron version-specific `import.meta.resolve` and `import()` result. |
| Absolute versus relative file page | `pages/here.html`, absent `pages/missing.html` | `loadFile` resolved URL, navigation, loaded bytes and missing-page outcome; use the same tree packaged and unpacked only after packaging is pinned. |
| Symlink, case and directory | `pages/alias.html -> here.html`, `pages/Case.html`, absent lowercase directory entry `pages/case.html`, `pages/dir/index.html` | Version-specific resolution and loadability on a recorded filesystem; keep case folding and directory fallback separate. |
| Static versus dynamic file script | `here.html` refers to `helper.js`; `dynamic.js` carries a different marker; `pages/missing.js` is absent | Direct request attribution and marker observation for each, with the missing-script control. URL base, CSP and encoding must be pinned. |
| Absolute versus missing preload | `preloads/ok.js`, absent `preloads/missing.js` | Window and session preload path resolution, execution/error, and package/ASAR behavior. |

The `helper.js`, `dynamic.js`, and `ok.js` markers mutate only an in-process global if a future runner executes them. No network, disk write, subprocess or privileged API appears in these payloads. This is a control design, not a resolver rule or parser choice. The accepted graph remains incomplete for all these cases.
