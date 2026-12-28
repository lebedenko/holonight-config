# Shared shortcut document

[Integration and acceptance](../../../docs/sdd/keyboard-shortcuts.md)

Config owns the XDG path, version 1 TOML and validation. A missing file
returns an unmanaged profile. The editor persists all action records as one
array so two writers cannot independently assign the same combination.
Each record has an id and ordered keys. No record inherits native defaults,
whereas an empty key array explicitly suppresses them. Custom records have
a display name and argv. Added application records carry a desktop entry ID.
The built-ins `app.files`, `app.settings` and `app.terminal` accept only
`id` and `keys`. Existing profiles need no migration.
The approved array contains assigned combinations with explicit replacement
permission. Removing an assignment also retires unused approvals.

The parser canonicalizes aliases, modifier order and XKB names with
libxkbcommon. It rejects modifier-only triggers, sequences, duplicate keys
and malformed records. The command editor splits quoted arguments without
expansion or execution. A shell is an explicit executable.

Use stageShortcuts with a readDocument baseline and restoreDocument on
application failure. Conditional restore protects concurrent changes. The
shortcut tests exercise the installed document conventions and rollback.
