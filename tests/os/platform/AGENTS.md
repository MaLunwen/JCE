# Platform CPU controls

`test_jce_window_adapter` exercises the GL renderer identification path with
counted DXGI ports on modern Windows. Test exact and UTF-8 names, known driver
suffixes, ambiguous matches, invalid PCI identifiers and incomplete enumerations.
The tests check resource release and ensure no display, CCD or graphics device
is required. Legacy Windows targets and other platforms exercise the unavailable
path and require both PCI outputs to be cleared. These controlled results do
not establish which physical GPU a running process uses.

Independent process-lease tests use `process_lease/controls.cmake` as one recipe
for canonical Windows Engine-domain registration and the explicit-SDK standalone
wrapper. Keep native provider build closure, integration/contract kinds, CPU
labels, timeouts and exact complete-owner mutation origins in that shared file.
The POSIX fault ports remain modeled behavior, never native POSIX/XP acceptance.

`test_jce_window_drop` feeds SDL's event queue and the production window
callback adapter. It checks old event offsets, mixed multi-item ordering,
target IDs and point coordinates, long UTF-8 payload ownership, nested
delivery and (when tracking is enabled) release of the owned strings.
The `old_file` control maps FILE back to OTHER and must fail the same assertions.
The window-flags fixture checks the native ID accessor. These CPU tests
do not perform a window-manager gesture. After an embedded Editor build,
`python tools/tests/run_desktop_drop_probe.py --arch x64 --variant release`
reuses its compiler and SDL/mimalloc package metadata in a separate validation
directory. Select `dist` for an existing Dist Editor. The runner checks the
current fixture and the old-file control's exact failing cases and exit codes.


Follow tests/AGENTS.md. The single-instance identity fixture consumes the full
actual Windows lock/publication/activation owner with counted native ports and
strict extracts of the Engine's rejection branch and complete shared constructor
failure tail. It uses the public JceAppResult and typed quit/destroy ports; the
minimal Engine shape supplies only fields accessed by those extracts. The port
models cleanup acceptance/refusal, never real SDL shutdown or heap retirement.
Assertions retain PID identity, native attention admission, DIST-visible logs,
lock ownership and bypass behavior, and additionally verify the failed result,
released constructor borrow, same-owner cleanup delegation and retained owner
when that dependency refuses. Complete Engine cleanup proof belongs to the
application fixtures. Do not restore the obsolete direct SDL_Quit/free path just
to make this extraction compile.

The old_pid control changes only the complete actual platform owner's PID
comparison. It must compile and fail ordinary unchanged identity assertions;
configuration/compilation failure is not accepted negative evidence. Generated
extracts use the shared write-if-changed helper and tracked source dependencies.
These controls do not activate windows or establish actual foreground focus.

The existing real input-record roundtrip fixture also checks the canonical
current-snapshot origin: capture retains it, update/ordinary apply/refusal/live
ingestion clear it, and EOF withdraws it even without an intervening update.
Only real record/open/replay functions create a replayed state. The complete
recorder stale-origin mutation omits its per-attempt reset and must compile
then fail ordinary unchanged assertions; WILL_FAIL alone is insufficient.
These tests use public host IO and no physical device/window.
