"""Opt-in current-user document handlers for an existing native editor."""
import ctypes
import hashlib
import ntpath
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile


APP_ID = "org.javacatengine.Editor"
PROG_ID = "JavaCatEngine.Editor.Document"
EXTENSIONS = (
    ".scene .scn .jce .jbundle .json .gltf .glb .obj .fbx .png .jpg .jpeg .webp .bmp "
    ".tga .hdr .wav .ogg .flac .mp3 .mp4 .webm .mov .txt .lua .js .py .cpp .c .h"
).split()
MIME_TYPES = (
    "application/x-jce-project application/x-jce-scene application/x-jce-bundle application/json application/octet-stream model/gltf+json "
    "model/gltf-binary model/obj image/png image/jpeg image/webp image/bmp audio/x-wav "
    "audio/ogg audio/flac audio/mpeg video/mp4 video/webm video/quicktime text/plain"
).split()
MIME_XML = b'''<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="application/x-jce-bundle"><comment>JCE Bundle</comment><glob pattern="*.jbundle"/></mime-type>
  <mime-type type="application/x-jce-scene"><comment>JCE scene</comment><glob pattern="*.scene"/><glob pattern="*.scn" weight="20"/></mime-type>
  <mime-type type="application/x-jce-project"><comment>JCE project document</comment><glob pattern="project.jce"/></mime-type>
</mime-info>
'''
MARKER = "JCE-Desktop-Registration-1"


def _atomic_write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stream:
        temp = Path(stream.name)
        try:
            stream.write(data)
            stream.close()
            temp.replace(path)
        finally:
            temp.unlink(missing_ok=True)


def _windows(action, exe, registry=None, notify=None):
    if registry is None:
        import winreg as registry
    root = registry.HKEY_CURRENT_USER
    base = r"Software\Classes" + "\\"
    verb = r"*\shell\JavaCatEngine.Open"
    command = f'"{exe}" -- "%1"'

    def read(key, name):
        try:
            with registry.OpenKey(root, base + key) as handle:
                return registry.QueryValueEx(handle, name)[0]
        except FileNotFoundError:
            return None

    def exists(key):
        try:
            with registry.OpenKey(root, base + key):
                return True
        except FileNotFoundError:
            return False

    def write(key, name, kind, value):
        with registry.CreateKey(root, base + key) as handle:
            registry.SetValueEx(handle, name, 0, kind, value)

    for key in (PROG_ID, verb):
        if exists(key):
            owner = read(key, "JCERegistration")
            if owner != MARKER:
                raise ValueError(f"unmanaged registry entry: {key}")
            if action == "remove" and ntpath.normcase(read(key, "JCEEditorPath") or "") != ntpath.normcase(str(exe)):
                raise ValueError(f"registration belongs to a different editor: {key}")
    text = registry.REG_SZ
    definitions = {
        PROG_ID: [("", "JCE document")],
        PROG_ID + r"\Application": [("ApplicationName", "JCE Editor")],
        PROG_ID + r"\DefaultIcon": [("", f'"{exe}",0')],
        PROG_ID + r"\shell\open\command": [("", command)],
        verb: [("", "JCE Editor"), ("Icon", f'"{exe}",0')],
        verb + r"\command": [("", command)],
    }
    if action == "install":
        for key in (PROG_ID, verb):
            write(key, "JCERegistration", text, MARKER)
            write(key, "JCEEditorPath", text, str(exe))
        for key, values in definitions.items():
            for name, value in values:
                write(key, name, text, value)
        for ext in EXTENSIONS:
            write(ext + r"\OpenWithProgids", PROG_ID, registry.REG_NONE, b"")
    else:
        if not exists(PROG_ID) and not exists(verb):
            return
        for ext in EXTENSIONS:
            try:
                with registry.OpenKey(root, base + ext + r"\OpenWithProgids",
                                      0, registry.KEY_SET_VALUE) as handle:
                    registry.DeleteValue(handle, PROG_ID)
            except FileNotFoundError:
                pass
        keys = set(definitions) | {PROG_ID + r"\shell", PROG_ID + r"\shell\open"}
        for key in sorted(keys, key=lambda item: -item.count("\\")):
            if exists(key):
                registry.DeleteKey(root, base + key)
    if notify is None:
        notify = ctypes.windll.shell32.SHChangeNotify
    notify(0x08000000, 0, None, None)  # SHCNE_ASSOCCHANGED / SHCNF_IDLIST


def _desktop_argument(value):
    # The desktop entry's string parser runs before the Exec argument parser.
    token = value.replace("%", "%%")
    for char in ('\\', '"', '`', '$'):
        token = token.replace(char, '\\' + char)
    return '"' + token.replace('\\', '\\\\') + '"'


def _desktop_exec(exe):
    # GIO checks argv[0] for existence before expanding %% field escapes.
    # Pass the path as a positional argument to a fixed exec invocation. The
    # program never contains interpolated filenames or document arguments.
    return " ".join(("/bin/sh", "-c", _desktop_argument('exec "$@"'), "jce",
                     _desktop_argument(str(exe)), "--", "%F"))


def _linux(action, exe):
    root = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share")
    if not root.is_absolute():
        raise ValueError("XDG_DATA_HOME must be absolute")
    desktop = root / "applications" / (APP_ID + ".desktop")
    mime = root / "mime/packages" / (APP_ID + ".xml")
    owner = hashlib.sha256(os.fsencode(exe)).hexdigest()
    owner_line = "X-JCE-Source=" + owner
    marker_line = "X-JCE-Registration=" + MARKER
    if desktop.exists() or desktop.is_symlink():
        lines = desktop.read_text(encoding="utf-8").splitlines()
        if desktop.is_symlink() or marker_line not in lines:
            raise ValueError(f"unmanaged desktop entry: {desktop}")
        if action == "remove" and owner_line not in lines:
            raise ValueError("registration belongs to a different editor")
    elif action == "remove":
        return
    if mime.is_symlink() or (mime.exists() and mime.read_bytes() != MIME_XML):
        raise ValueError(f"unmanaged MIME definition: {mime}")
    if action == "install":
        content = ("[Desktop Entry]\nType=Application\nName=JCE Editor\n"
                   f"Exec={_desktop_exec(exe)}\nTerminal=false\nCategories=Development;Graphics;\n"
                   f"MimeType={';'.join(MIME_TYPES)};\n{marker_line}\n{owner_line}\n")
        _atomic_write(desktop, content.encode("utf-8"))
        _atomic_write(mime, MIME_XML)
    else:
        mime.unlink(missing_ok=True)
        desktop.unlink()
    for tool, directory in (("update-mime-database", root / "mime"),
                            ("update-desktop-database", root / "applications")):
        command = shutil.which(tool)
        if command:
            subprocess.run([command, str(directory)], check=True)


def _macos(action, exe, directory=None, registrar=None):
    app = (directory or Path.home() / "Applications") / "JCE Editor.app"
    contents = app / "Contents"
    info = contents / "Info.plist"
    installed = contents / "MacOS/jce_editor"
    registrar = registrar or Path("/System/Library/Frameworks/CoreServices.framework/"
                                  "Frameworks/LaunchServices.framework/Support/lsregister")
    if app.exists() or app.is_symlink():
        if any(p.is_symlink() for p in (app, contents, info, installed.parent, installed)):
            raise ValueError(f"unexpected symbolic link in {app}")
        if not info.is_file():
            raise ValueError(f"unmanaged application bundle: {app}")
        metadata = plistlib.loads(info.read_bytes())
        if metadata.get("JCERegistration") != MARKER:
            raise ValueError(f"unmanaged application bundle: {app}")
        if action == "remove" and metadata.get("JCEEditorPath") != str(exe):
            raise ValueError("registration belongs to a different editor")
    elif action == "remove":
        return
    if action == "remove":
        # Preserve user additions. Refuse before unregistering or removing
        # any managed files when the installed bundle was customized.
        if (set(app.iterdir()) != {contents} or
                set(contents.iterdir()) != {info, installed.parent} or
                set(installed.parent.iterdir()) - {installed}):
            raise ValueError(f"application bundle has additional files: {app}")
        subprocess.run([str(registrar), "-u", str(app)], check=True)
        installed.unlink(missing_ok=True)
        info.unlink()
        installed.parent.rmdir()
        contents.rmdir()
        app.rmdir()
        return
    # The native image must live in Contents/MacOS so Cocoa identifies the
    # document-handling bundle and receives Finder's open-document events.
    metadata = {
        "CFBundleName": "JCE Editor", "CFBundleIdentifier": APP_ID,
        "CFBundleExecutable": installed.name, "CFBundlePackageType": "APPL",
        "CFBundleVersion": "1", "JCERegistration": MARKER, "JCEEditorPath": str(exe),
        "UTExportedTypeDeclarations": [
            {"UTTypeIdentifier": APP_ID + ".bundle", "UTTypeDescription": "JCE Bundle",
             "UTTypeConformsTo": ["public.data"],
             "UTTypeTagSpecification": {"public.filename-extension": ["jbundle"]}},
        ],
        "CFBundleDocumentTypes": [{
            "CFBundleTypeName": "JCE document", "CFBundleTypeRole": "Viewer",
            "LSHandlerRank": "Alternate", "LSItemContentTypes": [APP_ID + ".bundle", "public.data"],
            "CFBundleTypeExtensions": [s[1:] for s in EXTENSIONS],
        }],
    }
    installed.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=installed.parent, delete=False) as stream:
        temp = Path(stream.name)
        stream.close()
        try:
            shutil.copy2(exe, temp)
            temp.replace(installed)
        finally:
            temp.unlink(missing_ok=True)
    _atomic_write(info, plistlib.dumps(metadata))
    subprocess.run([str(registrar), "-f", str(app)], check=True)


def configure(host, action, editor):
    exe = Path(editor).expanduser().resolve()
    if any(ord(c) < 32 for c in str(exe)):
        raise ValueError("editor path contains a control character")
    if host == "windows" and exe.suffix.lower() != ".exe":
        raise ValueError("expected a Windows editor executable (.exe)")
    if action == "install" and (not exe.is_file() or
                                (host != "windows" and not os.access(exe, os.X_OK))):
        raise ValueError(f"editor executable unavailable: {exe}")
    backend = {"windows": _windows, "linux": _linux, "darwin": _macos}.get(host)
    if backend is None or action not in ("install", "remove"):
        raise ValueError(f"unsupported desktop registration: {host} {action}")
    backend(action, exe)
