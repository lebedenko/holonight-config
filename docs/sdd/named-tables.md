# Named table edits

Dynamic account names cannot be enumerated in a scalar schema. Each touched
table supplies its full path and a baseline from `namedFields`. Check all
descendant assignments under the existing document lock before applying the
scalar batch. Treat each account as one conflict unit so a credential change
cannot merge silently with a concurrent server change. Other tables can merge.

Remove assignments with the preserving editor. Use the parser's source span
and a decoded path check to remove an empty explicit header, leaving comments
in place. Reject unsafe forms and validate the complete result before replacement.
The document tests cover quoted keys, comments and concurrent additions.
