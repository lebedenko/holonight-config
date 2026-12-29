# Configuration correctness and performance

## Intent and constraints

Keep the component usable by existing C++20 consumers. Preserve the public snapshot,
value, result and appearance layouts, defaults, document versions and installation target.
The editor must preserve unrelated bytes and reject a candidate it cannot verify.
All parser state belongs to one operation except the immutable default appearance template
and default schema snapshot.

## Decoding

The codec reads exact TOML types. Numeric scale and dimension fields also accept integers.
The explicit v1 decoder normalizes and validates the model. A sparse v2 document overlays
a copy of the default table, skipping its version and warning about unknown fields.
The same decoder validates this projection in memory. The serializer uses short escapes
where available and Unicode escapes for other prohibited controls. Malformed snapshots
produce diagnostics with the path and available source coordinates.

## Document boundaries

- `document.cpp` implements lookups, semantic comparisons and schema validation. Two
  floating-point NaNs compare equal for edits. Revisions always compare exact bytes and existence.
- `document_parse.cpp` handles bounded reads, TOML parsing and snapshot collection.
  `detail/source_index.h` indexes line starts in one pass over an immutable revision.
  The first line begins after a UTF-8 BOM. ASCII columns use arithmetic, while a line
  with multibyte text stores codepoint offsets. This costs linear temporary space and
  avoids rescanning from the start for every source position.
- `document_patch.cpp` validates each literal as a single TOML assignment. Flattened
  inline members remain visible to readers. Only whole assignments can be patched.
  A scan tracks ordered multiline spans and maps real headers to segmented key paths.
  A set detects duplicate keys. Insertions at the same offset are grouped before a
  forward pass copies untouched ranges and rejects overlaps.
- `document_tables.cpp` finds contiguous named fields by prefix and renders ordered rows
  from their source spans. It shares parsed trees with scalar patching through
  `detail/document_internal.h`. Each modified candidate is parsed again and checked
  against the requested values. Successful edits return final validation warnings.
- `document_store.cpp` dispatches scalar, named, collection and conditional restore
  operations through a private variant. Staging captures the locked prior snapshot.

## Storage ownership and failure boundaries

Both writers use a move-only descriptor and a temporary path guard in
`detail/file_descriptor.h`. Linux temporary files use close-on-exec. Writes advance
on partial progress, retry interruptions and fail on zero progress. Checked close
invalidates the handle before calling Linux close, so cleanup cannot retry a failed close.

The preserving writer checks the document before locking and reads it again under the
canonical sibling lock. It writes the candidate, applies mode bits, syncs and closes,
then checks bounded bytes, existence, physical target and metadata before rename.
Rollback removal likewise checks exact bytes and target. A nonparticipating writer
can still race the last check. Rename releases temporary path cleanup. A subsequent
directory sync error returns the committed snapshot and any staged baseline.
The legacy writer retains its file-only sync guarantee.

## Acceptance

Native and installed consumer tests, standalone header builds, container acceptance
and integration, ASan and UBSan cover the component. Regression cases include all
prohibited controls, type mismatches, malformed snapshots, whole inline values,
NaNs, BOM and CRLF preservation, warnings, rollback and injected storage faults.

Use the [benchmark procedure](../../DEVELOPMENT.md#configuration-benchmarks) for
engineering comparisons. Require at least 5× speedup for parsing and nested insertion
at 8,000 keys, less than 3× median growth from 4,000 keys and no material appearance
regression. Keep timing thresholds out of CI. Against b1add5e on the same machine
with GCC 16.2, C++20 Release and toml++ 3.5.2, the medians were as follows.

| Operation | Baseline | Updated | Updated 4k to 8k |
| --- | ---: | ---: | ---: |
| Parse 8,000 keys | 298.18 ms | 4.33 ms | 2.04× |
| Nested insertion at 8,000 keys | 847.12 ms | 4.49 ms | 2.07× |
| Full save at 8,000 keys | 1,195.51 ms | 13.68 ms | 2.08× |
| Decode full v2 appearance | 24.93 µs | 9.67 µs | n/a |
