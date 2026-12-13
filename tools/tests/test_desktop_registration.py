"""Current-user registration behavior, with isolated filesystem/registry state."""
import json
import os
from pathlib import Path, PureWindowsPath
import plistlib
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.build import desktop_registration as desktop


class Key(str):
    def __enter__(self):
        return self

    def __exit__(self, *args):
        return False


class Registry:
    HKEY_CURRENT_USER, REG_SZ, REG_NONE, KEY_SET_VALUE = range(4)

    def __init__(self):
        self.values = {}

    def CreateKey(self, root, path):
        assert root == self.HKEY_CURRENT_USER
        parts = path.split("\\")
        for i in range(1, len(parts) + 1):
            self.values.setdefault("\\".join(parts[:i]), {})
        return Key(path)

    def OpenKey(self, root, path, *args):
        assert root == self.HKEY_CURRENT_USER
        if path not in self.values:
            raise FileNotFoundError(path)
        return Key(path)

    def QueryValueEx(self, key, name):
        if name not in self.values[key]:
            raise FileNotFoundError(name)
        value, kind = self.values[key][name]
        return value, kind

    def SetValueEx(self, key, name, _, kind, value):
        self.values[key][name] = value, kind

    def DeleteValue(self, key, name):
        if name not in self.values[key]:
            raise FileNotFoundError(name)
        del self.values[key][name]

    def DeleteKey(self, root, key):
        assert not any(other.startswith(key + "\\") for other in self.values)
        del self.values[key]


class DesktopRegistrationTests(unittest.TestCase):
    def test_windows_writes_only_owned_candidate_and_optional_verb(self):
        registry = Registry()
        notify = mock.Mock()
        ext = registry.CreateKey(registry.HKEY_CURRENT_USER, r"Software\Classes\.json")
        registry.SetValueEx(ext, "", 0, registry.REG_SZ, "OtherApp.Json")
        choices = registry.CreateKey(registry.HKEY_CURRENT_USER, ext + r"\OpenWithProgids")
        registry.SetValueEx(choices, "Other.Handler", 0, registry.REG_NONE, b"")
        prog = r"Software\Classes" + "\\" + desktop.PROG_ID
        # Mock removable drives, including Windows quoting on non-Windows hosts.
        first_drive, second_drive = map(PureWindowsPath, ("C:/", "D:/"))
        first = first_drive / "Portable Folder" / "JCE Editor.exe"
        second = second_drive / "New Path" / "编辑器.exe"
        for editor in (first, second, second):
            desktop._windows("install", editor, registry, notify)
            self.assertEqual(registry.QueryValueEx(ext, "")[0], "OtherApp.Json")
            self.assertIn(desktop.PROG_ID, registry.values[choices])
            self.assertEqual(registry.QueryValueEx(prog + r"\shell\open\command", "")[0],
                             f'"{editor}" -- "%1"')
        with self.assertRaisesRegex(ValueError, "different editor"):
            desktop._windows("remove", first, registry, notify)
        desktop._windows("remove", second, registry, notify)
        desktop._windows("remove", second, registry, notify)
        self.assertEqual(registry.QueryValueEx(ext, "")[0], "OtherApp.Json")
        self.assertEqual(set(registry.values[choices]), {"Other.Handler"})
        self.assertNotIn(prog, registry.values)
        self.assertNotIn(r"Software\Classes\*\shell\JavaCatEngine.Open", registry.values)
        self.assertEqual(notify.call_count, 4)
        registry.CreateKey(registry.HKEY_CURRENT_USER, prog)
        with self.assertRaisesRegex(ValueError, "unmanaged"):
            desktop._windows("install", first, registry, notify)


    @unittest.skipUnless(os.name == "nt", "requires native Windows registry")
    def test_windows_native_registry_in_private_temporary_hive(self):
        import ctypes
        import uuid
        import winreg
        branch = r"Software\JavaCatEngine-Registration-Test-" + uuid.uuid4().hex
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, branch) as root:
            class ScopedRegistry:
                HKEY_CURRENT_USER = root

                def __getattr__(self, name):
                    return getattr(winreg, name)

            registry = ScopedRegistry()
            temp = tempfile.TemporaryDirectory()
            self.addCleanup(temp.cleanup)
            exe = Path(temp.name) / "Portable Editors" / "JCE 编辑器.exe"
            base = r"Software\Classes" + "\\"
            doc = str(Path(temp.name) / "Documents and Settings" / "多 字.png")

            def remove_fixture(path):
                with winreg.OpenKey(root, path, 0, winreg.KEY_READ) as handle:
                    count = winreg.QueryInfoKey(handle)[0]
                    children = [winreg.EnumKey(handle, i) for i in range(count)]
                for child in children:
                    remove_fixture(path + "\\" + child)
                winreg.DeleteKey(root, path)

            try:
                desktop._windows("install", exe, registry, lambda *args: None)
                with winreg.OpenKey(root, base + desktop.PROG_ID + r"\shell\open\command") as handle:
                    command = winreg.QueryValueEx(handle, "")[0].replace("%1", doc)
                parse = ctypes.windll.shell32.CommandLineToArgvW
                parse.argtypes = (ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int))
                parse.restype = ctypes.POINTER(ctypes.c_wchar_p)
                count = ctypes.c_int()
                argv = parse(command, ctypes.byref(count))
                try:
                    self.assertEqual(argv[:count.value], [str(exe), "--", doc])
                finally:
                    ctypes.windll.kernel32.LocalFree(ctypes.cast(argv, ctypes.c_void_p))
                desktop._windows("remove", exe, registry, lambda *args: None)
                with winreg.OpenKey(root, base + r".json\OpenWithProgids") as handle:
                    with self.assertRaises(FileNotFoundError):
                        winreg.QueryValueEx(handle, desktop.PROG_ID)
            finally:
                remove_fixture("Software")
        winreg.DeleteKey(winreg.HKEY_CURRENT_USER, branch)

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("gio") and
                         shutil.which("desktop-file-validate") and shutil.which("update-mime-database")
                         and shutil.which("update-desktop-database"), "Linux desktop utilities unavailable")
    def test_linux_gio_launch_real_unicode_arguments_and_preserve_defaults(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = Path(temp)
            exe = tree / 'JCE 编辑器 "preview" $ =100%.bin'
            result = tree / "arguments.json"
            exe.write_text("#!" + sys.executable + "\nimport json,sys,os\n"
                           "with open(os.environ['JCE_ARG_RECEIPT'], 'w') as out:\n"
                           "    json.dump(sys.argv[1:], out)\n")
            exe.chmod(0o755)
            defaults = tree / "config/mimeapps.list"
            defaults.parent.mkdir()
            before = b"[Default Applications]\napplication/json=other.desktop;\n"
            defaults.write_bytes(before)
            data = tree / "share"
            env = dict(os.environ, XDG_DATA_HOME=str(data), XDG_CONFIG_HOME=str(defaults.parent),
                       JCE_ARG_RECEIPT=str(result), XDG_DATA_DIRS="/usr/local/share:/usr/share")
            cli = [sys.executable, str(ROOT / "scripts/jce.py"), "desktop"]
            entry = data / "applications" / (desktop.APP_ID + ".desktop")
            def run(*args):
                return subprocess.run([*args], env=env, check=True, capture_output=True, text=True)
            run(*cli, "install", "--editor", str(exe))
            run("desktop-file-validate", str(entry))
            paths = [tree / "一 二.jbundle", tree / "-test file.png"]
            for path in paths:
                path.write_bytes(b"bundle fixture")
            mime = run("gio", "info", "-a", "standard::content-type", str(paths[0]))
            self.assertIn("application/x-jce-bundle", mime.stdout)
            handler = run("gio", "mime", "application/x-jce-bundle")
            self.assertIn(entry.name, handler.stdout)
            run("gio", "launch", str(entry), *(str(path) for path in paths))
            for _ in range(60):
                if result.exists() and result.stat().st_size:
                    break
                time.sleep(.05)
            self.assertEqual(json.loads(result.read_text()), ["--", *(str(p) for p in paths)])
            self.assertEqual(before, defaults.read_bytes())
            with self.assertRaises(subprocess.CalledProcessError):
                run(*cli, "remove", "--editor", str(tree / 'another'))
            self.assertTrue(entry.exists())
            run(*cli, "remove", "--editor", str(exe))
            self.assertFalse(entry.exists())
            self.assertEqual(before, defaults.read_bytes())

    def test_macos_native_bundle_metadata_and_owned_removal(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = Path(temp)
            exe = tree / "Editor File"
            exe.write_bytes(b"native-image-fixture")
            exe.chmod(0o755)
            apps = tree / "Applications"
            with mock.patch.object(subprocess, "run") as call:
                desktop._macos("install", exe, apps, Path("lsregister"))
                bundle = apps / "JCE Editor.app"
                info = plistlib.loads((bundle / "Contents/Info.plist").read_bytes())
                self.assertEqual(info["CFBundleDocumentTypes"][0]["LSHandlerRank"], "Alternate")
                self.assertIn("jbundle", info["CFBundleDocumentTypes"][0]["CFBundleTypeExtensions"])
                self.assertEqual((bundle / "Contents/MacOS/jce_editor").read_bytes(), exe.read_bytes())
                call.assert_called_with(["lsregister", "-f", str(bundle)], check=True)
                with self.assertRaisesRegex(ValueError, "different editor"):
                    desktop._macos("remove", tree / "Other", apps, Path("lsregister"))
                user_file = bundle / "Contents/keep.txt"
                user_file.write_text("keep")
                with self.assertRaisesRegex(ValueError, "additional files"):
                    desktop._macos("remove", exe, apps, Path("lsregister"))
                self.assertTrue((bundle / "Contents/MacOS/jce_editor").exists())
                user_file.unlink()
                desktop._macos("remove", exe, apps, Path("lsregister"))
                call.assert_called_with(["lsregister", "-u", str(bundle)], check=True)
                self.assertFalse(bundle.exists())


if __name__ == "__main__":
    unittest.main()
