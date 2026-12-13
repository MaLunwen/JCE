"""Validate reusable Conan 2 CMakeDeps output for a native embedded editor."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess


_PACKAGE = re.compile(rb'^set\([^\s()]+_PACKAGE_FOLDER_RELEASE\s+"([^"$;]+)"\)\s*$', re.M)


def _file_digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _package_state(generators: Path, home: Path) -> str | None:
    """Verify CMakeDeps inputs and live immutable package manifests on disk.

    For unrecognized generator or Conan cache layouts, run the ordinary install.
    The cache database digest catches newly exported revisions even while the
    previous package is still present. No database query or mutation is needed.
    """
    generated = {}
    packages = set()
    databases = set()
    for file in generators.iterdir():
        if file.name.startswith("."):
            continue
        if not file.is_file():
            return None
        data = file.read_bytes()
        generated[file.name] = hashlib.sha256(data).hexdigest()
        if file.name.endswith("-data.cmake"):
            matches = _PACKAGE.findall(data)
            if len(matches) != 1:
                return None
            package = Path(matches[0].decode("utf-8"))
            if not package.is_absolute():
                return None
            packages.add(package)
    if not packages or "conan_toolchain.cmake" not in generated:
        return None
    settings = home / "global.conf"
    if settings.exists() and "core.cache:root_database_folder" in settings.read_text(encoding="utf-8"):
        return None
    manifests = {}
    for package in packages:
        manifests[str(package)] = _file_digest(package / "conanmanifest.txt")
        database = next((parent / "cache.sqlite3" for parent in package.parents
                         if (parent / "cache.sqlite3").is_file()), None)
        if database is None:
            return None
        databases.add(database)
    stores = {}
    for database in databases:
        if Path(str(database) + "-journal").exists():
            return None
        stores[str(database)] = _file_digest(database)
        wal = Path(str(database) + "-wal")
        if wal.exists():
            stores[str(wal)] = _file_digest(wal)
    return hashlib.sha256(json.dumps([generated, manifests, stores],
                                     sort_keys=True).encode()).hexdigest()


def _request(driver, command, env, home):
    """Snapshot the effective request before and after a successful install."""
    if not (driver.ROOT / "conanfile.py").is_file():
        return None
    extra = {}
    for name in ("remotes.json", "global.conf", "settings_user.yml"):
        config = home / name
        if config.is_file():
            extra[name] = _file_digest(config)
    extensions = home / "extensions"
    if extensions.is_dir():
        for file in sorted(extensions.rglob("*")):
            if file.is_file() and "__pycache__" not in file.parts:
                extra[file.relative_to(home).as_posix()] = _file_digest(file)
    executable = shutil.which("conan", path=env.get("PATH", env.get("Path")))
    if not executable:
        return None
    version = subprocess.check_output([executable, "--version"], env=env,
                                      stderr=subprocess.DEVNULL, timeout=15)
    environment = hashlib.sha256(json.dumps(env, sort_keys=True).encode()).hexdigest()
    return {"inputs": driver.conan_generation_fingerprint(command, env),
            "configuration": extra, "executable": str(Path(executable).resolve()),
            "version": version.decode().strip(), "environment": environment}


def _observe(function, *args):
    try:
        return function(*args)
    except (OSError, ValueError, subprocess.SubprocessError):
        # Missing/unrecognized metadata disables just this reuse opportunity.
        return None


def install(driver, command, toolchain, env, *, cacheable):
    enabled = cacheable and not driver.DRY_RUN
    marker = toolchain.parent / ".jce-embedded-conan.json"
    home = Path(env.get("CONAN_HOME") or Path.home() / ".conan2")
    if enabled:
        before = _observe(_request, driver, command, env, home)
        try:
            saved = json.loads(marker.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            saved = None
        if before is not None and isinstance(saved, dict) and saved.get("request") == before:
            outputs = _observe(_package_state, toolchain.parent, home)
            if outputs and saved == {"schema": 1, "request": before, "outputs": outputs}:
                driver.log("Conan metadata and packages unchanged (reuse embedded editor)")
                return True
        marker.unlink(missing_ok=True)
    driver.export_conan_recipes(env)
    driver.run(command, cwd=driver.ROOT, env=env)
    if enabled and before is not None:
        outputs = _observe(_package_state, toolchain.parent, home)
        if outputs and before == _observe(_request, driver, command, env, home):
            receipt = {"schema": 1, "request": before, "outputs": outputs}
            temporary = marker.with_suffix(".tmp")
            try:
                temporary.write_text(json.dumps(receipt, sort_keys=True), encoding="utf-8")
                os.replace(temporary, marker)
            except OSError as error:
                driver.log(f"Conan metadata prepared; could not save reuse receipt: {error}")
        elif outputs:
            driver.log("Conan reuse deferred: configuration inputs changed during installation")
        else:
            driver.log("Conan reuse unavailable for this generated package or store layout")
