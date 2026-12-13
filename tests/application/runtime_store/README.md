# Actual Runtime, Lua and HostStore integration

The shared recipe compiles complete current Runtime, script host bridges, Lua
implementation/vtable/generated bindings, HostStore, Core text service, Platform
native lease/path and identity owners. Existing SDK dependencies supply the
remaining services. Transparent bind/install/unbind observers forward the actual
functions; the Runtime allocation port injects only constructor OOM. Stats uses
an explicit callback backend through the real Core facade, independently of real
threaded LOCAL text storage.

Actual Lua on_start observes both services and frozen identity, queues write,
polls completion, reads and polls exact text. Destruction runs Lua's final write
before unbinding. Controls also cover bound-close refusal, final commit, identity
mismatch, NULL-store gameplay, viewport refusal and allocation failure. The
omitted-bind variant checks its real observer before attempting close so ordinary
assertions do not create a use-after-free oracle.

Each process has a 45-second budget and finite IO polling. Before opening, the
fixture resolves the exact official child, requires authoritative ABSENT and
exclusively creates a sibling claim containing its exact ID. PRESENT/UNKNOWN
never permit opening or recursive cleanup. Cleanup additionally needs the claim
to still match, recorded pre-open absence, successful owned child creation and
the original absolute-root/prefix/ID containment check. An unknown unowned child
and its claim are preserved. Real preexisting-file and directory/sentinel
controls verify preservation; omitting absence admission must fail ordinarily.
This is cooperative fixture ownership under trusted stable parents, not atomic
exclusive-directory creation or hostile concurrent replacement protection.
No game project,
Engine window, GPU or SDK refresh participates. This qualifies Lua only;
SDK-provided optional VM registration does not qualify another language.
