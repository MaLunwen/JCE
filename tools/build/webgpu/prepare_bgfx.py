"""Stage the pinned bgfx browser adapter without modifying the provider checkout."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile


def stage(source: Path, output: Path, git: str) -> None:
    package = Path(__file__).resolve().parent
    fingerprints = json.loads((package / "bgfx-browser-source.json").read_text())
    source = source.resolve(strict=True)
    output = output.resolve()
    if output.is_relative_to(source.parent):
        raise ValueError("output must be outside the bgfx source tree")

    inputs = {}
    for name, expected in fingerprints.items():
        content = (source / name).read_text(encoding="utf-8").encode("utf-8")
        if hashlib.sha256(content).hexdigest() != expected:
            raise ValueError(f"unqualified bgfx browser input: {name}")
        inputs[name] = content

    output.mkdir(parents=True, exist_ok=True)
    # Git applies only to the temporary copies. Ignore the caller's worktree
    # and index environment, since this directory is an independent staging area.
    env = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
    env["GIT_CEILING_DIRECTORIES"] = str(output)
    with tempfile.TemporaryDirectory(dir=output) as scratch:
        staging = Path(scratch)
        for name, content in inputs.items():
            (staging / name).write_bytes(content)
        for patch in ("bgfx-browser.patch", "bgfx-browser-adapter-power.patch",
                      "bgfx-browser-depth.patch", "bgfx-browser-pacing.patch",
                      "bgfx-browser-opaque.patch", "bgfx-browser-material.patch",
                      "bgfx-browser-shade-batch.patch", "bgfx-browser-bindings.patch",
                      "bgfx-browser-gl-depth.patch"):
            subprocess.run([git, "apply", "--whitespace=nowarn", str(package / patch)],
                           cwd=staging, env=env, check=True)
        for name in inputs:
            current = output / name
            generated = staging / name
            if not current.exists() or current.read_bytes() != generated.read_bytes():
                generated.replace(current)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--git", default="git")
    args = parser.parse_args()
    stage(args.source, args.output, args.git)
