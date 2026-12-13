# Bounded document-content CPU controls

Configure this standalone fixture with an existing matching JCE SDK, the existing
Conan CMake toolchain/prefix, and immutable Unity/doctest source directories. It performs
no Conan install, download, Editor/SDK build or graphics initialization. Reuse one
`build/tests/public-sdk-controls/obj/<variant>` cache and at most two jobs.

```text
cmake -S tests/middleware/ui/standalone -B build/tests/public-sdk-controls/obj/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=<existing-conan-toolchain> -DJCE_SDK_DIR=<matching-sdk> -DJCE_UNITY_SOURCE_DIR=<existing-unity-source> -DJCE_DOCTEST_SOURCE_DIR=<existing-doctest-source>
cmake --build build/tests/public-sdk-controls/obj/release --parallel 2
ctest --test-dir build/tests/public-sdk-controls/obj/release --output-on-failure --parallel 1
```

Positive controls use real archive/VFS and actual raw/cooked CPU codec owners.
Provider failure and allocation/close counters are explicit ports. The old
wire variants must fail ordinary assertions, not crash; CTest marks them WILL_FAIL.
C99 facade/current C++20 Rml bridge and public-header compilation are separate
from executed rendering. No real Rml layout, font parser, cache teardown or GPU
pixels are certified by these CPU controls. Same-size stored payload CRC remains
separate from the provider's decode/size failure contract.

The shared `doc_source_controls.cmake` compiles the actual memory-document owner
against counted Context/collection ports. It observes the exact source URL and
unchanged markup, legacy labels, pre-load caps and OOM rollback. Its omitted-URL
variant must fail. This is argument/ownership evidence, not a real Rml parser,
relative-resource load or visual proof.

The render ownership fixture compiles the complete actual render-interface class,
geometry storage and allocation helpers. Rml/backend calls are counted CPU ports;
standard vector operations use a local failure-injecting allocator. Object,
vertex-copy, index-copy, backend memory/create and texture-registry failures are
bounded independently. Source-owned handles zero/max and malformed wide values
exercise Load/Generate/Render/Release and normal context retirement. Four exact
missing-wire controls must fail ordinary assertions. None is a physical GPU
release or real Rml layout/texture acceptance test.

The bound-host source cases read real files from two independent roots, mutate
caller root storage, recreate a source, reject invalid/escaping addresses and
verify exact encoded PNG bytes. The forwarded capped-reader port reports an
incomplete read only after a real native read; the content owner must refuse it
and release its buffer once. Separate whole-owner missing-binding, missing-cap
and missing-complete-read variants must compile and fail unchanged ordinary
assertions. Global loose and previous PAK sources cannot fill a bound-root miss;
explicit FS compatibility/PAK modes retain their own coverage. This is encoded
content/read ownership evidence; PNG decoding remains in the image fixture and
Rml consumption, visible pixels and native host failure coverage remain separate.

The existing real-Rml default-font fixture additionally runs with bgfx Noop and
no window. It consumes actual relative RML, RCSS and a tiny PNG from copied host
roots; canonical URL, loaded style values, dimensions, Noop texture counts and
create/destroy/recreate observations must agree. The actual C facade covers
allocation refusal and invalid roots. A same-owner omitted-host-source variant
must fail ordinary assertions. This certifies CPU decode/layout and Noop resource
admission/retirement, never physical GPU pixels, presentation or application FPS.
The current OS/path owner and complete path fixture cover native qualification;
an old-normalizer control must fail retained UNC/root assertions.
