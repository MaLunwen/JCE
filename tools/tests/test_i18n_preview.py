"""Exercise the normal locale checks with a partial catalog and an inherited label."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parents[1]


class PreviewCatalogTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.repo = Path(self.temp.name)
        catalogs = self.repo / "editor/resources/assets/i18n"
        (catalogs / "preview").mkdir(parents=True)
        self.english = catalogs / "en.json"
        self.preview = catalogs / "preview/fr.json"
        self.base = {"_meta.nativeName": "English", "menu.help": "Help",
                     "button.open": "Open", "button.close": "Close"}
        self.french = {"_meta.nativeName": "Français", "menu.help": "Aide",
                       "button.open": "Ouvrir"}
        self.save(self.english, self.base)
        self.save(self.preview, self.french)

    @staticmethod
    def save(path, data):
        path.write_bytes(json.dumps(data, ensure_ascii=False).encode("utf-8") + b"\n")

    def check(self, script, *args, expected=0):
        proc = subprocess.run([sys.executable, str(TOOLS / script), *args], cwd=self.repo,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(proc.returncode, expected, proc.stdout.decode("utf-8", errors="replace"))

    def test_partial_tier_keeps_required_ui_and_explicit_complete_gate(self):
        files = [str(self.english), str(self.preview)]
        self.check("sort_i18n.py", *files)
        self.check("sort_i18n.py", "--check", "--strict", *files)
        self.check("sort_i18n.py", "--check", "--require-complete", *files, expected=1)
        self.check("lint/i18n_audit.py")
        self.save(self.preview, {"_meta.nativeName": "Français", "menu.helo": "Aide"})
        self.check("lint/i18n_audit.py", expected=1)

    def test_complete_tier_rejects_unknown_ui_keys_but_allows_extra_metadata(self):
        full = self.english.with_name("de.json")
        files = [str(self.english), str(full)]
        self.save(full, {**self.base, "_meta.fallback": "en"})
        self.check("sort_i18n.py", *files)
        self.check("sort_i18n.py", "--check", "--strict", *files)
        self.save(full, {**self.base, "button.typo": "Taste"})
        self.check("sort_i18n.py", *files)
        self.check("sort_i18n.py", "--check", "--strict", *files, expected=1)

    def test_inherited_and_translated_sibling_ids_must_stay_distinct(self):
        self.check("lint/check_i18n_dup_values.py")
        self.save(self.preview, {**self.french, "button.open": "Close"})
        self.check("lint/check_i18n_dup_values.py", expected=1)


if __name__ == "__main__":
    unittest.main()
