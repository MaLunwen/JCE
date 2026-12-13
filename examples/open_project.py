"""Open one known JCE example without copying its assets or changing the project."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

CATALOG = Path(__file__).resolve().parent
ROOT = CATALOG.parent
PROJECTS = {
    "cinderwatch": ("Cinderwatch", "resources", "src/main.c", "js"),
    "elemental_serenity": ("ElementalSerenity", "resources/assets", "src/main_portable.c", "lua"),
}


def source_manifest(name):
    project = ROOT / "tests" / "consumers" / name
    manifest = project / "jce_project.json"
    if not manifest.is_file():
        raise ValueError(f"Missing local JCE project: {manifest}. See examples/{name}/README.md.")
    data = json.loads(manifest.read_text(encoding="utf-8-sig"))
    target, assets, entry, language = PROJECTS[name]
    if (data.get("target") != target or data.get("source_assets") != assets
            or language not in data.get("required_languages", [])):
        raise ValueError(f"Unexpected project identity or language: {manifest}")
    asset_root = (project / assets).resolve()
    scene = (asset_root / data["startup_scene"]).resolve()
    if asset_root not in scene.parents:
        raise ValueError(f"Startup scene outside project assets: {scene}")
    for required in (project / "CMakeLists.txt", project / entry, scene):
        if not required.is_file():
            raise ValueError(f"Missing local project file: {required}")
    return manifest


def published_bundle():
    directory = CATALOG / "elemental_serenity"
    bundle = directory / "elemental_serenity.jbundle"
    record = json.loads((directory / "BUNDLE_PROVENANCE.json").read_text(encoding="utf-8"))
    if (record["file"] != bundle.name or record["bytes"] != bundle.stat().st_size
            or record["sha256"] != hashlib.sha256(bundle.read_bytes()).hexdigest()):
        raise ValueError(f"Bundle differs from BUNDLE_PROVENANCE.json: {bundle}")
    return bundle


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("example", choices=PROJECTS)
    parser.add_argument("--source", action="store_true", help="Open the local authoring project")
    parser.add_argument("--editor", type=Path, help="Path to a trusted JCE Editor executable")
    parser.add_argument("--check", action="store_true", help="Validate the entry without starting the editor")
    args = parser.parse_args()
    try:
        if args.example == "elemental_serenity" and not args.source:
            document = published_bundle()
        else:
            document = source_manifest(args.example)
        print(document, flush=True)
        if args.check and args.editor is None:
            return 0
        if os.name != "nt" and args.editor is None:
            parser.error("Specify the JCE Editor executable with --editor")
        editor = (args.editor or ROOT / "dist/editor/JCE-editor-windows-x64.exe").resolve()
        if not editor.is_file() or (os.name == "nt" and editor.suffix.lower() != ".exe"):
            parser.error(f"JCE Editor unavailable: {editor}. Supply --editor with the executable path.")
        if not args.check:
            subprocess.Popen([str(editor), "--", str(document)], cwd=ROOT, shell=False)
        return 0
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    sys.exit(main())
