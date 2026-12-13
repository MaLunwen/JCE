# Owned VM text controls

The two fixtures include the complete actual Lua/QuickJS owners and generated
bindings. They use real Lua 5.4 and QuickJS values, allocation failures and
exception handling, with transparent resource/CString retirement observers.
Lua's forwarding allocator rejects both ordinary allocation and emergency-GC
retry while an owned result is live. QuickJS uses real `JS_NewRuntime2`
allocator callbacks. Neither fixture substitutes a fake string-copy VM API.

Successful and failed component/render copies, missing/releaser-truncated
hosts, empty/UTF-8/escaped strings and results larger than 1 MiB are distinct
checks. Raw NUL input must fail before host delivery; literal escape text is
ordinary. Lua text assets retain explicit output lengths including NUL bytes.
JSON conversion OOM must retire the actual Core tree; existing text/JSON and
private-header/host-ABI tests also run in the standalone cohort.

Complete-owner unprotected-copy, missing-NUL and old-optional-conversion
mutations must compile and fail ordinary runtime assertions. An explicit
`JCE_OWNED_TEXT_BEFORE_DIR` additionally selects preserved original owners.
Old leaked resources are reclaimed by fixture teardown after recording the
failure; panic, crash and link failures are not successful negative oracles.
The Lua/Python differential now requires no producer and LIVE0 on both sides
when json_free is absent. Its C transport uses the unchanged real copy-out ABI.

The standalone CMake entry requires explicit existing SDK, verified immutable
Unity source and Conan CMakeDeps paths. It performs no dependency fetch, SDK
refresh, app/Editor launch or GPU work. These CPU controls do not implement or
qualify durable storage, JS asset readers or all other language conversions.

Keep the runtime's absolute zero-live check on CString conversion OOM. A
dependency-internal retained reference is a failed cleanup observation even
when host delivery and all binding-visible CStrings were correctly retired;
report those scopes separately rather than making that cohort pass. The
current QuickJS public-API reproducer and its success/OOM contrast belong to
the build receipt, without modifying dependency source or guessing refcounts.
