# Independent process lease controls

This isolated Windows C99 fixture builds complete current Platform owners against
an explicit existing SDK and immutable Unity source. It fetches nothing. Native
controls use real processes and a real cross-thread contender, including same
path contention, distinct paths, normal/abrupt process retirement and coexistence
with the unchanged legacy application lock. No window or GPU is created.

`controls.cmake` is the sole registration and mutation recipe. The canonical
Windows Platform suite includes it with in-tree Core/SDL targets and the normal
Engine-domain test helper; this directory's standalone wrapper supplies explicit
SDK/Unity targets instead. Kinds, CPU labels, native provider build dependency,
timeouts and exact source origins are preserved in both registrations.

Typed Windows and POSIX native ports exercise allocation, refused acquisition,
cleanup-only owners, Windows close retry and both POSIX EINTR outcomes. An
uncertain fake-native owner remains live through assertions; fixture-only heap
retirement afterward does not change its reported state. The POSIX ports are
not POSIX or XP execution certification. Folder controls include the complete
adapter, official SDL ownership boundaries, invalid components, short output
and pre-SDL Unix environment refusal. Compiled omitted-operation variants must
produce ordinary assertion failures; a compiler error is not accepted evidence.

Use the shared build driver's MSVC environment, configure this directory with
`JCE_DIR` and `JCE_UNITY_SOURCE_DIR`, then build with at most two jobs. All fixture
C targets reject implicit function declarations. This is not an SDK refresh,
application lifecycle, hostile-filesystem, remote-filesystem or graphical test.
