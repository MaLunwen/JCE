"""Qt-style catalog filters must preserve native dialog behavior."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lint"))
from i18n_format import format_difference


class FileFilterFormatTest(unittest.TestCase):
    def test_translated_labels_and_compound_extensions(self):
        en = "Scenes (*.scene *.scene.json);;All files (*.*)"
        self.assertEqual(format_difference(en, "场景 (*.scene *.scene.json);;所有文件 (*.*)"), "")
        self.assertEqual(format_difference("All files (*)", "すべてのファイル (*)"), "")

    def test_reject_changed_extensions_and_separators(self):
        source = "Bundle (*.jbundle *.json);;All files (*.*)"
        for bad in (
            "资源包 (*.jundle *.json);;所有文件 (*.*)",
            "资源包 (*.json *.jbundle);;所有文件 (*.*)",
            "资源包 (*.jbundle*.json);;所有文件 (*.*)",
            "资源包 (*.jbundle *.json);所有文件 (*.*)",
            "资源包 (*.jbundle *.json)；；所有文件 (*.*)",
            "资源包（*.jbundle *.json）;;所有文件 (*.*)",
            "资源包 (*.jbundle *.json);;所有文件 (*)",
            "资源包 (*.jbundle *.json);; (*.*)",
            "资源包 (*.jbundle *.json)",
        ):
            with self.subTest(value=bad):
                self.assertIn("file filter", format_difference(source, bad))

    def test_ordinary_prose_is_not_a_file_filter(self):
        self.assertEqual(format_difference("Open a scene (*.scene) to continue.", "打开场景后继续。"), "")
        self.assertEqual(format_difference("Loading {0}", "正在加载 {0}"), "")
        self.assertIn("printf", format_difference("Selected %u", "已选择 %s"))


if __name__ == "__main__":
    unittest.main()
