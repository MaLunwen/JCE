# Script VM string ownership

Lua and QuickJS generated bindings come from `tools/scriptgen/emit_lua.py` and
`emit_js.py`, joined with the existing public host declarations and exposure
metadata. Regenerate with the sole `gen_script_bindings.py`; never patch only
the generated C. `owned_string_release` requires both producer and releaser
before producing anything. Missing pairs answer nil/null, as the C copy-out
ABI already does. Keep borrowed results distinct from owned host strings.

Lua must reserve stack before acquiring a host value. Its private protected
operation uses nonallocating setup, catches copy/conversion errors, retires
the resource once, then rethrows the original Lua error. The same owner covers
component/render strings, explicit-length asset bytes and the Core JSON tree
during the existing depth/node-limited conversion. Never add an arbitrary
global string cap or replace the asset reader's existing result/error policy.

VM strings passed to host C-string parameters reject embedded NUL using the
actual VM length. Preserve ordinary empty strings, UTF-8, escape text, numeric
coercions and optional defaults. QuickJS supplied optional conversion failure
returns its exception and cleans earlier CString acquisitions before host
delivery. Diagnostic-only strings and borrowed host outputs are separate.

The actual Lua/QuickJS allocator-fault controls and complete-owner mutations
are described in `tests/middleware/script/owned_text/README.md`. They prove CPU
VM ownership and marshalling only. JavaScript still has no handwritten
`asset_read_text`/`asset_read_json` implementation; exposure metadata alone does
not make those bindings available. This repair adds no storage service.


The independent save_* sized-host tail forwards bounded asynchronous text-store
requests. Fixed16lowerhex request strings avoid64-bit rounding across language
number models. Producers pair with save_text_free, not scene JSON ownership.
Submission envelopes allocate before admitting work, so OOM cannot hide an
accepted write; poll-copy failure never consumes the owned result. Poll/release
perform no filesystem IO and workers never call the VM. Missing paired callback
answers unavailable/nil, and legacy short hosts retain zeroed optional members.
Generated bindings and CPU source controls are not native durable Session proof.
