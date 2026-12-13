# Project identity metadata

The Resource API `jce_project_identity_parse_json` admits one optional root
`project_id` from explicit length-delimited JSON. The value is exactly 32
lowercase hexadecimal characters, with at least one nonzero character. A valid
result copies it and a terminator into caller-owned storage of at least 33 bytes.
Other results clear a writable output. Nothing is retained or generated.

Input is one strict JSON object of 1..1,048,576 bytes. Zero length never means
strlen. Raw NUL and active decoded NUL escapes are refused before the existing
Core parser; literal escaped-backslash text remains ordinary JSON. Multiple
decoded-identical identity keys are invalid, including literal/escaped aliases.
A single escaped key spelling is accepted. Nested identity keys do not select
the root identity. Unrelated ordinary fields are not modified or interpreted.
Malformed, oversized, wrong-typed or invalid identity input and allocation
failure are INVALID. A valid object without the key is ABSENT.

Parsing uses the shared Core JSON parser synchronization. This metadata owner
adds no separate lock or global-configuration ownership. Caller buffers must
remain valid and must not be concurrently modified. Any allocator-hook or
process-locale configuration must finish before JSON use and remain fixed;
shared mutable document trees remain outside the parser's protection.

`jce_project_identity_compare` accepts two explicit byte/length declarations.
Only NULL/0 denotes absence; empty non-NULL input is invalid. Invalid input
dominates absence. Equal valid IDs give VALID, unequal valid IDs give CONFLICT,
and either absent declaration gives ABSENT. ABSENT is not equality, agreement
or permission to fall back to the other identity.
Comparison uses no JSON or allocation and is thread-safe while its borrowed
input buffers remain valid and are not concurrently modified.

The byte parser and comparison remain metadata-only services. The carrier
owners below perform bounded IO, carrier validation, selection and lifetime
freezing. None generates identities, creates a writable namespace, implements
project creation/migration, adds script transport or provides durable storage.
Missing legacy identity cannot authorize persistence through a path, display
name or CWD guess.

## Explicit source and packaged carriers

`jce_project_read_identity` reads only the supplied Project's manifest path.
That path must be fully qualified and normalize within the existing host-path
facade. A relative path, missing/unreadable file or an over-budget document is
INVALID, not permission to consult an active VFS or a different CWD project.
The current load/new APIs may retain relative input paths despite their
absolute-path documentation; this identity reader fails closed rather than
changing those older APIs' gameplay or save semantics. The reader owns and
releases its capped host buffer. General project saving retains the unknown
root project_id and other extension nodes without taking ownership of them.
Host normalization is not a symlink sandbox.

Bundle packing admits only `<explicit project_root>/jce_project.json`, resolving
a relative input root once at the explicit build boundary. No project root or
an absent legacy manifest/key gives ABSENT. A present invalid declaration
refuses the new build. Valid identity participates in the input hash and is
copied into each embedded Bundle manifest and its sidecar. Changing or removing
only that declaration invalidates reuse. A cached catalog hash is a hint, not
identity proof: both the reused embedded manifest and its cached sidecar must retain the
admitted declaration. Missing, wrong-ID or unreadable sidecars take the ordinary
rebuild path before reuse output is written. An
explicit valid identity whose complete generated Bundle manifest exceeds the
1 MiB admission budget refuses publication instead of dropping the identity.
Other project extension nodes are neither modified nor packed as identity.

Opaque File and mounted Catalog owners retain their admitted manifest's copied
status/ID. `jce_bundle_file_project_identity` does not reopen source metadata.
`jce_bundle_catalog_project_identity` accepts only the requested already-mounted
entry with a positive reference count, not an unrelated authoring project or
an unmounted/lazily selected catalog row. Each package can report its own
identity; catalog-local IDs and dependencies never invent a project identity.
Legacy otherwise-valid oversized or invalid identity metadata may still load
for ordinary gameplay while reporting INVALID/unavailable identity.

Public inspection serializes the File getter into
`bundle.project_identity = {status, id}`. Status is `valid`, `absent`, `invalid`
or `conflict`; id is the 32-byte string only for valid, otherwise null. The
inspector does not scan a second document to infer identity. A legacy report
without this record is not proof that a declared project_id survived packing.

## Runtime boot and immutable session state

`jce_runtime_boot_project_identity_load_pak` selects only the packaged
`__jce__/runtime_boot.json` entry, bounds its size before allocation and validates
both identity and the existing runtime boot contract. A missing entry is
ABSENT; malformed/present-invalid metadata is INVALID. It never consults an
unrelated source project. The stock App selects this result before creation;
when it has no PAK, it explicitly supplies ABSENT.

`jce_runtime_create_with_identity` is additive. It copies the declaration before
VM installation and initial script callbacks. VALID requires exactly 32 valid
bytes; ABSENT/INVALID/CONFLICT require a zero byte count, with no borrowed ID
retained. A malformed tuple becomes INVALID but does not prevent ordinary
runtime creation. Existing constructors delegate with ABSENT. The opaque
Runtime retains one immutable copied result across updates and scene changes;
`jce_runtime_project_identity` exposes it without a late setter or host cache.
The descriptor and existing public structures do not grow. Usual owner-thread
and lifetime rules apply; none of these getters makes stale handles valid.

All copy getters require caller output capacity of at least 33 bytes. On VALID
they write 32 bytes plus NUL; every other result clears the first writable byte.
Bad arguments/short output are INVALID. Editor Source Play uses its explicit
Project, while File/Catalog preview selects the opened package instead of an
unrelated open authoring project. Missing or invalid identity keeps gameplay
available and persistence unavailable; no store has been added by this phase.
