# Project identity carrier controls

The standalone C99 controls compile the complete current Bundle pack/manifest/
loader, Project, runtime_boot and Runtime owners against an explicit existing
SDK and unchanged dependencies. The SDK supplies unchanged split Runtime and
middleware objects; new private Runtime state is appended without shifting old
field offsets. This fixture is not a refreshed or deployable SDK.

Pass `JCE_SDK_DIR`, the verified immutable `JCE_UNITY_SOURCE_DIR`, and the existing
Conan generator directory via `CMAKE_PREFIX_PATH` when configuring this directory.
Use a build directory under `build/tests/`, Release/MT matching the SDK, and at
most the active coordinated job budget. No fetch, install or full SDK build is
performed. CTest bounds every case to 30 seconds.

Existing owner fixtures exercise real archive generation/admission, ID-only
cache add/change/removal, mismatched archive and dropped/wrong/missing-sidecar reuse, selected mounted Catalog
lifetime, strict/bounded Boot and unknown project extension preservation.
Runtime uses actual Lua callbacks and a transparent forwarding observer at its
existing private VM-install dependency: the constructor's ID must already be
visible before that dependency executes, and caller mutation cannot change it.
Observer assertions occur after construction, preserving normal negative-case
Runtime teardown. Eight exact dropped-wire controls must fail by ordinary Unity
assertions rather than crash or timeout. Environment-only cooked-texture and
external-scene cases remain explicitly ignored when their inputs are absent.

The two small CLI targets compile the real existing Bundle producer and inspector
with their existing SDL entry/IO adapters. They permit external inspection-chain
controls without rebuilding the SDK or opening a window. None of these controls
certifies Editor pixels, a final App, GPU behavior, durable persistence or an
untested platform.
