"""Exercise the read-only inventory against real local Git indexes."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "audit"))
import workspace_inventory as inventory


class WorkspaceInventoryTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.git("init", "-q")
        self.git("config", "user.name", "Inventory Test")
        self.git("config", "user.email", "inventory@example.invalid")
        self.git("config", "core.autocrlf", "false")
        self.git("config", "core.excludesFile", str(self.root / "no-global-ignore"))
        self.git("config", "core.hooksPath", str(self.root / "no-hooks"))
        self.git("config", "commit.gpgSign", "false")
        for name in ("AGENTS.md", "editor/AGENTS.md", "editor/scene/AGENTS.md",
                     "engine/AGENTS.md", "editor/scene/old file.c", "engine/shared.c",
                     "engine/deleted.c", ".gitignore"):
            self.write(name, "out/\n" if name == ".gitignore" else name + "\n")
        self.git("add", "--all")
        self.git("commit", "-qm", "base")

    def git(self, *args, check=True):
        return subprocess.run(["git", *args], cwd=self.root, capture_output=True,
                              check=check, text=True, encoding="utf-8")

    def write(self, name, value):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(value.encode("utf-8"))

    def test_inventory_preserves_index_and_distinguishes_overlapping_states(self):
        self.git("mv", "--", "editor/scene/old file.c", "engine/renamed file.c")
        self.write("engine/shared.c", "staged\n")
        self.git("add", "engine/shared.c")
        self.write("engine/shared.c", "worktree\n")
        (self.root / "engine/deleted.c").unlink()
        self.write("editor/scene/音符.txt", "new\n")
        self.write("out/tmp", "ignored\n")
        index = self.root / ".git/index"
        before = (hashlib.sha256(index.read_bytes()).digest(), index.stat().st_mtime_ns)
        report = inventory.collect(self.root)
        self.assertEqual(before, (hashlib.sha256(index.read_bytes()).digest(), index.stat().st_mtime_ns))
        self.assertEqual(report["counts"], {"head_files": 8, "index_files": 8, "changed": 4,
                                            "staged": 2, "unstaged": 2, "untracked": 1,
                                            "cross_module_rename_or_copy": 1})
        changes = {row["path"]: row for row in report["changes"]}
        self.assertEqual(changes["engine/renamed file.c"],
                         {"path": "engine/renamed file.c", "xy": "R ", "from": "editor/scene/old file.c",
                          "module": "engine", "from_module": "editor/scene"})
        self.assertEqual(changes["engine/shared.c"]["xy"], "MM")
        self.assertEqual(changes["editor/scene/音符.txt"]["module"], "editor/scene")
        self.assertEqual(report["modules"]["editor/scene"]["outgoing_rename_or_copy"], 1)
        self.assertNotIn("out/tmp", changes)
        self.assertEqual(report["top_level"]["editor"], {"head_files": 3, "index_files": 2})
        self.assertIn("4 changed", inventory.summarize(json.loads(json.dumps(report))))

    def test_merge_conflict_is_a_single_unmerged_path(self):
        original = self.git("symbolic-ref", "--short", "HEAD").stdout.strip()
        self.git("checkout", "-qb", "inventory-other")
        self.write("engine/shared.c", "other\n")
        self.git("commit", "-qam", "other")
        self.git("checkout", "-q", original)
        self.write("engine/shared.c", "main\n")
        self.git("commit", "-qam", "main")
        self.assertNotEqual(self.git("merge", "--no-edit", "inventory-other", check=False).returncode, 0)
        report = inventory.collect(self.root)
        self.assertEqual(report["changes"], [{"xy": "UU", "path": "engine/shared.c", "module": "engine"}])
        self.assertEqual(report["counts"], {"head_files": 8, "index_files": 8, "changed": 1, "unmerged": 1})


if __name__ == "__main__":
    unittest.main()
