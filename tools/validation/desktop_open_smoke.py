"""Exercise a built GUI editor's public document launch in isolated profiles."""
import argparse
import ctypes
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import time


def child_environment(profile, engine_log):
    # A portable editor should open these fixtures without inheriting a
    # headless build request, scene override, autoplay, dev assets or captures.
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("JCE_")}
    env.update(JCE_EDITOR_PROFILE_DIR=str(profile), JCE_LOG_FILE=str(engine_log),
               JCE_MULTI_INSTANCE="1", JCE_WINDOW_HIDDEN="1",
               JCE_WINDOW_NOT_FOCUSABLE="1", JCE_MAX_SECONDS="35")
    return env


def windows_env_path(path):
    # Profile selection uses CRT getenv. Prefer an existing ASCII short name
    # for non-ASCII TEMP roots when Windows has one; positional files always
    # use the original wide command line. A relative log name needs no alias.
    if os.name != "nt" or str(path).isascii():
        return path
    short_path = ctypes.windll.kernel32.GetShortPathNameW
    short_path.argtypes = (ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint)
    short_path.restype = ctypes.c_uint
    needed = short_path(str(path), None, 0)
    if needed:
        buffer = ctypes.create_unicode_buffer(needed)
        count = short_path(str(path), buffer, needed)
        if 0 < count < needed and buffer.value.isascii():
            return Path(buffer.value)
    return path


def json_object(path):
    try:
        data = json.loads(path.read_bytes())
        return data if isinstance(data, dict) else {}
    except (ValueError, OSError):
        return {}


def path_matches(value, expected):
    if not isinstance(value, str) or not os.path.isabs(value):
        return False
    norm = lambda path: os.path.normcase(os.path.normpath(path))
    return norm(value) == norm(str(expected))


def inspect_trial(directory, label, exit_code, actions, session_key, session_path, preview=None):
    profile = directory / (label + "-profile")
    engine_log = directory / (label + "-engine.log")
    process_log = directory / (label + "-process.log")
    text = b"\n".join(p.read_bytes() for p in (engine_log, process_log) if p.is_file())
    log = text.replace(b"\\", b"/")
    # Console caps formatted messages at 255 bytes. Compare the complete
    # available byte prefix (even when it splits a UTF-8 character), then
    # independently require the unabbreviated path from its persisted owner.
    missing = []
    for action in actions:
        path = preview if action == "preview" else session_path
        marker = f"external file: action={action} path='{path.as_posix()}'".encode("utf-8")
        if marker[:255] not in log:
            missing.append(action)
    persisted = json_object(profile / "editor-session.json").get(session_key)
    state_ok = path_matches(persisted, session_path)
    identities = sorted({raw.decode("ascii") for raw in re.findall(
        rb"desktop profile lock: (JCE-profile-[0-9a-f]+(?:-[0-9a-f]+)+)", log)})
    result = {"scenario": label, "exit": exit_code, "actions": actions, "profile_locks": identities,
              "session_field": session_key, "expected_path": str(session_path),
              "persisted_path": persisted, "session_matches": state_ok, "missing_actions": missing}
    if preview is not None:
        # File Viewer persists open tabs under the active PROJECT, not under
        # the user profile. The project fixture is fresh before this trial.
        kv = json_object(session_path / ".jce/editor-state.json").get("kv")
        tabs = ([value for key, value in kv.items() if key.startswith("fileviewer.tab.") and value]
                if isinstance(kv, dict) else [])
        preview_ok = any(path_matches(path, preview) for path in tabs)
        result.update(preview_expected=str(preview), persisted_tabs=tabs, preview_matches=preview_ok)
        state_ok = state_ok and preview_ok
    result["ok"] = state_ok and exit_code == 0 and not missing
    return result


def trial(executable, directory, label, paths, actions, session_key, session_path, preview=None):
    profile = directory / (label + "-profile")
    profile.mkdir()
    # Relative to the new fixture workspace; keep the CRT environment value
    # ASCII even when the user's TEMP folder contains non-ASCII characters.
    env = child_environment(windows_env_path(profile), label + "-engine.log")
    command = [str(executable), "--", *map(str, paths)]
    with (directory / (label + "-process.log")).open("wb") as output:
        try:
            result = subprocess.run(command, cwd=directory, env=env, stdout=output,
                                    stderr=subprocess.STDOUT, timeout=120, check=False)
            exit_code = result.returncode
        except subprocess.TimeoutExpired:
            exit_code = "timeout"
        except OSError as exc:
            exit_code = f"launch failure: {exc}"
    return inspect_trial(directory, label, exit_code, actions, session_key, session_path, preview)


def warm_trial(executable, directory, manifest, cold):
    # Require observed, distinct physical profile lock identities from this
    # binary's two hidden launches before allowing any normal singleton launch.
    locks = [row["profile_locks"] for row in cold]
    if not (all(row["ok"] for row in cold) and all(len(ids) == 1 for ids in locks)
            and len({ids[0] for ids in locks}) == len(locks)):
        return {"scenario": "warm", "ok": False, "reason": "isolated profile locks not proven"}
    label = "warm"
    profile = directory / (label + "-profile")
    project = directory / "warm-project"
    project.mkdir()
    (project / "jce_project.json").write_bytes(manifest.read_bytes())
    (project / "assets").mkdir()
    profile.mkdir()
    source = directory / "二次 启动.txt"
    source.write_text("warm desktop document", encoding="utf-8")
    env = child_environment(windows_env_path(profile), "warm-engine.log")
    # The normal lock is deliberately bypassed for hidden capture windows.
    # Use a nonfocusable window only in this physically isolated profile.
    del env["JCE_MULTI_INSTANCE"], env["JCE_WINDOW_HIDDEN"]
    env["JCE_MAX_SECONDS"] = "50"
    sender_env = dict(env, JCE_LOG_FILE="warm-sender-engine.log")
    sender_code = None
    reason = ""
    try:
        with (directory / "warm-process.log").open("wb") as output:
            primary = subprocess.Popen([str(executable), "--", str(project)], cwd=directory,
                                       env=env, stdout=output, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + 80
                while primary.poll() is None and time.monotonic() < deadline:
                    owners = list(profile.glob("desktop-open-*/owner"))
                    if len(owners) == 1:
                        try:
                            if re.fullmatch(rb"[a-f0-9]{32}", owners[0].read_bytes()):
                                break
                        except FileNotFoundError:
                            pass
                    time.sleep(.1)
                else:
                    reason = "primary did not publish its private inbox"
                if not reason:
                    with (directory / "warm-sender-process.log").open("wb") as sender_out:
                        sender = subprocess.run([str(executable), "--", source.name], cwd=directory,
                            env=sender_env, stdout=sender_out, stderr=subprocess.STDOUT,
                            timeout=65, check=False)
                        sender_code = sender.returncode
                primary.wait(timeout=70)
            finally:
                if primary.poll() is None:
                    primary.kill()
                    primary.wait()
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {"scenario": label, "ok": False, "reason": str(exc)}
    result = inspect_trial(directory, label, primary.returncode, ["project", "preview"],
                           "last_project", project, preview=source)
    sender_bytes = b"\n".join(path.read_bytes() for path in (
        directory / "warm-sender-engine.log", directory / "warm-sender-process.log") if path.is_file())
    acknowledged = b"Desktop open request acknowledged by existing instance" in sender_bytes
    sender_opened = b"external file: action=" in sender_bytes or b"desktop profile lock:" in sender_bytes
    result.update(sender_exit=sender_code, acknowledged=acknowledged,
                  sender_initialized_gui=sender_opened)
    if reason:
        result["reason"] = reason
    result["ok"] = result["ok"] and not reason and sender_code == 0 and acknowledged and not sender_opened
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path, help="new result directory")
    args = parser.parse_args(argv)
    exe = args.editor.resolve()
    if not exe.is_file():
        parser.error(f"editor executable missing: {exe}")
    directory = args.output.resolve()
    try:
        directory.mkdir(parents=True, exist_ok=False)
    except OSError as exc:
        parser.error(f"cannot create fresh result directory: {exc}")
    project = directory / "sample-project"
    assets = project / "assets"
    assets.mkdir(parents=True)
    scene = assets / "测试 сцена.scene.json"
    scene.write_text(json.dumps({"contract": {"name": "jce.scene", "major": 1, "minor": 0},
                                 "scene": {"version": 1, "entities": []}}), encoding="utf-8")
    manifest = project / "jce_project.json"
    manifest.write_text(json.dumps({"name": "DesktopOpenSmoke", "target": "DesktopOpenSmoke",
                                    "source_assets": "assets", "required_languages": []}),
                        encoding="utf-8")
    document = directory / "资源 café α.txt"
    document.write_text("JCE desktop file-open smoke\n", encoding="utf-8")
    trials = [
        trial(exe, directory, "project-and-preview", [project, document], ["project", "preview"],
              "last_project", project, preview=document),
        trial(exe, directory, "scene", [scene.relative_to(directory)], ["scene"],
              "last_scene_path", scene),
    ]
    trials.append(warm_trial(exe, directory, manifest, trials))
    report = {"ok": all(row["ok"] for row in trials), "trials": trials}
    (directory / "checks.json").write_text(json.dumps(report, ensure_ascii=True, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=True))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
