# Native physics debug query controls

`test_jce_physics_debug_range.cpp` compiles the complete production query with
real immutable Bullet collision worlds, shapes and BVHs. It covers the original
52-byte allocation, invalid descriptors, moved camera/body, exact retained
character priority, giant spanning meshes, candidate/node and triangle bounds,
crossing triangles, scaled/rotated compounds, and explicit unsupported BVHs.
The new query TU is compiled directly into this contract target; no renderer
or private exported SDK symbol is needed.

Preserve `test_jce_physics_debug_mesh.cpp` and the ordinary-failing old-quota
control after indexed-reader refactors. Source-variant radius-disabled and
character-disabled controls must compile before expected ordinary assertion
failures count as evidence. CPU ASan/UBSan old-header caller execution, textual
ABI append checking and real C99/C++ header inclusion are separate checks.
None certifies Windows graphics, full SDK consumers, runtime lifecycle, frame
latency or performance gains on a capture recorded before these changes.

## Character idle support

`test_jce_character_slope.c` drives the public API against actual Bullet and
samples position/velocity after simulation. A settled 18-degree walkable box
must stay within 1 cm over five seconds of exact-zero commands. Flat support,
steep sliding, jumps, ray-near-but-unsupported falls and a dynamic striker's
collision impulse are independent controls. The existing character platform
and layer suites remain required. Repeated move, move-to-jump, zero/substep
force retirement and a refused NULL-world step cover pending support-force
lifetime. These CPU checks do not certify a rebuilt SDK or native game run.
`character_slope_controls.cmake` compiles complete-owner repeated-force and
jump-force variants. Each must fail the unchanged ordinary assertions after
successful compilation; CTest's WILL_FAIL alone is not direct failure evidence.
Support destruction/movement between move and step must produce ordinary free
fall. Moving a finite support sideways before move must reject an obsolete
contact anchor even when a ground-fan ray still hits. Recycled body slots are
tested with stale generation-packed handles so old mutations cannot withdraw
a new support's pending force.
