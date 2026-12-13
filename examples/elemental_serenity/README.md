# Elemental Serenity single-file Bundle

Open `elemental_serenity.jbundle` in the JCE editor. This is the normal audio/content
portable Lua variant for Windows. The single Bundle carries its scene, scripts,
assets and project RenderPipeline settings without loose sidecars. Font bytes
are excluded; the host supplies its default font.

On Windows, [open_project.cmd](open_project.cmd) checks the published bytes
against [BUNDLE_PROVENANCE.json](BUNDLE_PROVENANCE.json) before opening the
Bundle. It uses Python 3 on PATH and `dist/editor/JCE-editor-windows-x64.exe`.
To select a different local editor, run the first command below from the JCE root.
The last two commands require the separate local authoring tree in
`tests/consumers/elemental_serenity/` and, for building, a compatible embedded SDK.

```powershell
python -I examples/open_project.py elemental_serenity --editor "dist/editor/JCE-editor-windows-x64.exe"
python -I examples/open_project.py elemental_serenity --source
python scripts/jce.py build-project tests/consumers/elemental_serenity --sdk dist/sdk/windows-x64-dist-embedded --arch x64 --variant dist --delivery-profile embedded
```

Source and terms: [SOURCE_AND_TERMS.md](SOURCE_AND_TERMS.md).
Repository source license: [LICENSE](LICENSE). Asset-specific notices retain their original terms.

SHA-256: `e46cc9a1b9b5e5a4741b7eb8682fa25befe7ac7d2e462dd027e0e5d77e743395` (6874857 bytes).

The package matches the maintained scene and restores its blue sky. Its requested
antialiasing policy is FXAA on/TAA off; this is a content correction, not a
same-quality performance gain. All 63 Archive entries passed integrity checks.
The exact Bundle was opened in Windows Editor and completed two Play/Stop cycles.
A separately built public SDK consumer was exercised on Windows D3D12/Intel for
seasons, weather and camera movement; normal exit and CPU cleanup were verified
in a separate session from the longer interactive run.

These observations do not certify every feature, pixel parity, GPU completion,
audio output correctness, physical low-end performance or all-platform support.
See [BUNDLE_PROVENANCE.json](BUNDLE_PROVENANCE.json) and
[BUNDLE_VARIANT.md](BUNDLE_VARIANT.md) for exact inputs and validation scope.
