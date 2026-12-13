# Cinderwatch for JCE

This catalog opens the local JCE adaptation of
[kevintngo/cinderwatch](https://github.com/kevintngo/cinderwatch).
The original Three.js project remains separate. The upstream
[MIT license](https://github.com/kevintngo/cinderwatch/blob/main/LICENSE)
is preserved in [LICENSE](LICENSE). JCE engine code and tools retain their
[repository license](../../LICENSE).

## Open the authoring project

This entry requires the local JCE source in `tests/consumers/cinderwatch/`.
A public catalog checkout alone does not contain that source or a playable
Cinderwatch archive. The original Three.js checkout cannot substitute for it.

On Windows, double-click [open_project.cmd](open_project.cmd) with Python 3
on PATH and the local x64 editor installed. Alternatively, from the JCE root
run the following commands to check the project, then open it.

```powershell
python -I examples/open_project.py cinderwatch --check
python -I examples/open_project.py cinderwatch --editor "dist/editor/JCE-editor-windows-x64.exe"
```

The editor receives the original local `jce_project.json`. Its startup scene is
`resources/scenes/cinderwatch.scene.json`. The check verifies the manifest,
entry source and startup scene paths. It does not run the game or audit the
full asset graph.

The default editor can open the source project. To run its native callbacks
in the editor, configure the editor build with `-DJCE_EDITOR_LINK_CINDERWATCH=ON`
while the local sources are present, then rebuild the editor. The dedicated
application build below includes its own host.

## Build the application

The project uses JavaScript and a native C99 host. Audio, the HUD, range
rings and post-processing use project code. Web builds also use a custom HTML
shell. A content Bundle alone cannot reproduce those host integrations.
Use the consumer build for gameplay testing. The project needs matching JCE
SDKs and the project's pre-staged shaders for each Dist target.

```powershell
python scripts/jce.py app tests/consumers/cinderwatch --arch x64 --variant dist --sdk dist/sdk/windows-x64-dist-embedded --delivery-profile embedded
python scripts/jce.py app tests/consumers/cinderwatch --arch wasm --variant dist --sdk dist/sdk/wasm-dist
```

The SDK paths are local examples. Select the corresponding installed SDK
if yours is elsewhere. The build driver reuses the local project caches.
Generated applications, raw captures and authoring assets stay outside this
catalog. Review any additional asset and dependency notices before distributing
a built application.
