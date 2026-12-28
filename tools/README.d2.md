# Offline Mavericks cache coverage

This development tool checks a staged 13F1911 snapshot with Python 3.9 or later.
Use a quiescent, read-only copy. It reads the five D1 files listed below and
both dyld v1 caches under `private/var/db/dyld` (or a materialized
`var/db/dyld` in an export). Use regular files and real directories.
On systems without Python's `dir_fd` support, run the single-threaded CLI.
It temporarily changes its working directory to open each component without
following symlinks, then restores it before reading the file.
It never starts programs from the snapshot, edits files or rebuilds caches.

```sh
python3 -B tools/d2_report.py --root "$snapshot" --expect patched \
  --record "$reviewed_record" --record-sha256 "$trusted_digest"
```

Use `--expect original` for stock or restored copies. The default manifest
directory is `tests/patch/manifests`. Use `--manifests DIR` for fixtures.
Add `--safari` to inventory the private Safari framework. This always fails
coverage because no build is approved. Version and architecture are
descriptive hints. The framework signature stays unverified.

## Independent evidence

Obtain the record and its trusted full SHA-256 separately through your
fixture review process. A digest computed from the supplied record on the
spot cannot establish its authority. Keep generation inputs, the reference
snapshot, identity and location evidence, and signature review with that
record. No production record ships here. If evidence is unavailable leave
the case open. The synthetic example in `tests/test_d2_report.py` shows how
to assemble the JSON and exercise the command.

The top-level JSON object contains these fields.

- `build` must be `13F1911`. Use nonempty strings for `generation` (one
  rebuild of both architectures) and `provenance` (reference to the review).
- `files` is an ordered array of objects. Each has `path` and `manifest`,
  the lowercase SHA-256 of the exact corresponding D1 manifest. The order is
  `/usr/lib/libxml2.2.dylib`, `/usr/lib/libicucore.A.dylib`,
  `/usr/lib/libxslt.1.dylib`,
  `/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation`,
  `/usr/lib/libarchive.2.dylib`.
- `caches` has keys `x86_64` and `i386`. Each value contains `sha256` of the
  complete cache, `authenticity` and `trust` (each requires an independent
  verdict of `approved`), and `images` keyed by the five absolute paths.
- Each image has `uuid` (32 lowercase hex digits from the reviewed image)
  and `offsets`. This object maps decimal string D1 slice offsets to integer
  virtual offsets from that image's cached Mach-O header. A synthetic
  example is `{"256":512}`. Corroborate every correspondence independently
  against that layout. Raw byte matches, equal counts and another machine's
  offsets are insufficient. Include every hunk for the architecture except
  the standalone signature command edits at slice offset 0 or 16. Those
  remain mandatory in the file check. Include i386 libarchive for D1
  coverage even though the catalogue has no direct cache edit for it.

## Interpreting JSON output

Exit 0 requires complete coverage in the requested state. Exit 1 means
incomplete, unexpected or unsupported evidence. Exit 2 indicates a usage
error. Check each file, cache and image separately. A file can pass while
its image is absent. A missing cache cannot establish image absence.
Unrecognized transformations, including differences from relocation, stay
unresolved. File results require both the full D1 digest and every slice
observation. Cache checks require matching generation digests, image
identities and bounded, disjoint observations within each image.

The measured signature result covers supported SHA-1 CodeDirectory formats
with 4 KiB pages and contiguous or mapping-aligned scatter coverage.
Mavericks can record a [signature extending to EOF](https://github.com/apple-oss-distributions/dyld/blob/dyld-239.4/launch-cache/dyld_cache_format.h#L41)
with size zero. For a [header-bearing `__TEXT` at file offset zero](https://github.com/apple-oss-distributions/dyld/blob/dyld-239.4/launch-cache/update_dyld_shared_cache.cpp#L1781-L1785),
the verifier uses the cache mapping to locate the segment.
Mavericks can also retain the [original size of a shared `__LINKEDIT`](https://github.com/apple-oss-distributions/dyld/blob/dyld-239.4/launch-cache/update_dyld_shared_cache.cpp#L1987-L2008)
after packing it. The verifier checks its starting location and excludes
that segment from observations. Other formats may be refused. The verifier does not authenticate CMS or
establish signer trust. External verdicts are reported separately.

A snapshot cannot show which library a process loaded. Review timestamped
rebuild and restart records and both architectures' runtime observations
separately for each generation. Repeat after another rebuild. Keep
effectiveness testing separate. No real cache layout is certified by
the synthetic tests.

Run the host tests with
`python3 -B -m unittest discover -s tests -p 'test_d2*.py'`.
