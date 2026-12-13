# JCE example catalogs

The two GitHub adaptations below use JCE. Their authoring projects live
under `tests/consumers/`. Each catalog describes its dependencies and license.
Reusable build tools remain under `tools/`.

| Catalog | Published content | Authoring source / terms |
|---|---|---|
| [Cinderwatch](cinderwatch/README.md) | [Open the local JCE project](cinderwatch/open_project.cmd), JS and native host | [Original](https://github.com/kevintngo/cinderwatch), [MIT](cinderwatch/LICENSE) |
| [Elemental Serenity](elemental_serenity/README.md) | [Portable Lua Bundle](elemental_serenity/elemental_serenity.jbundle), [Windows launcher](elemental_serenity/open_project.cmd) | [Original](https://github.com/SahilK-027/Elemental-Serenity), [terms](elemental_serenity/SOURCE_AND_TERMS.md) |

For either adaptation, use [open_project.py](open_project.py) from the
repository root. Pass `--check` to verify the entry without launching an
editor, or `--editor` with the path to a trusted JCE Editor executable.
The Windows launchers use Python 3 on PATH and the local x64 editor in
`dist/editor/`. These commands leave the source assets in place.

```powershell
python -I examples/open_project.py cinderwatch
python -I examples/open_project.py elemental_serenity
python -I examples/open_project.py elemental_serenity --source
```

The Elemental Serenity Bundle opens directly in the editor. Running
Cinderwatch requires its local authoring project and native host. See the
project descriptions above for build instructions and license coverage.

Consumers develop through public API/SDK entry points and `scripts/jce.py` with
explicit project inputs. Original external repositories stay outside Git and
unchanged. Build trees, cooked caches, raw evidence and private materials remain
ignored. Source licenses and per-asset terms retain their own scope; migration
alone does not establish redistribution rights or visual/functional acceptance.
