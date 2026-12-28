# Preserving edits to TOML arrays of tables

## Contract

An ordered collection is a single conflict value. The document API keeps
the scalar ABI and existing snapshot representation. Callers use
`tableEntries` to obtain the ordered field maps. A missing key produces an
empty sequence. A non-table element is an error. Keys are segmented so a
literal dot in a segment remains distinct from a nested key.

A `TableEdit` carries the original snapshot, key and desired row order.
A row can reference one original position once. Omit a position to remove
that entry, or omit the source to insert a new entry. On existing entries,
missing fields stay untouched, null removes a field and a typed value sets it.
Original indices have meaning only against this snapshot.

`patchTables` previews a transaction. `saveTables` repeats preparation under
the existing canonical-target lock. Both accept scalar changes so a schema
version and first entry can be written together. Validation runs on the
current document and final candidate. A conflict from save includes the
locked disk snapshot for review. Setting `reviewed` changes the comparison
baseline for this collection only. The original row references stay intact.
A second divergent disk edit requires another review.

## Preservation and failure boundaries

toml++ identifies headers, keys and values. Source spans are converted from
Unicode columns to byte offsets. Complete blocks include their preceding
comment lines and attached child tables. Inline entries keep their array
syntax. Missing collections use double-bracket headers. Interleaved unrelated
tables, overlapping replacements and edits whose intended fields cannot be
verified fail closed with `UnsupportedPatch`.

The editor reparses the candidate, compares ordered fields, then compares the
remaining TOML trees with the collection removed. Existing storage handles
symlink and revision checks, mode retention, file sync, rename and directory
sync. `DurabilityFailure` carries the committed snapshot. Identical edits
converge without replacement.

## Acceptance

Run the document and storage fault cases, the installed C++ consumer and
`task check`. Cover combined creation, quoted and segmented keys, CRLF,
Unicode, multiline values, adjacent tables, inline comments, ordering,
conflict review, unsupported layouts and pre/post-rename failures.
