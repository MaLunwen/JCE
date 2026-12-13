"""Actual subprocess contention controls; caller supplies the focused binary."""
import pathlib
import queue
import subprocess
import sys
import tempfile
import threading
import uuid

exe = pathlib.Path(sys.argv[1]).resolve()
children = []
def run(*args):
    p = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, encoding="utf-8", timeout=15)
    print(args, p.returncode, p.stdout, p.stderr, flush=True)
    assert p.returncode == 0
    return p

def hold(path):
    p = subprocess.Popen([str(exe), "hold", str(path)], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8")
    children.append(p)
    q = queue.Queue()
    threading.Thread(target=lambda: q.put(p.stdout.readline()), daemon=True).start()
    assert q.get(timeout=15).strip() == "READY"
    return p

try:
    folder = pathlib.Path(run("folder", "LeaseTest" + uuid.uuid4().hex).stdout.strip())
    assert folder.is_absolute() and folder.is_dir()
    folder.rmdir()  # Remove only the newly created empty test leaf, never its parents.
    with tempfile.TemporaryDirectory(prefix="jce-lease-") as directory:
        root = pathlib.Path(directory)
        a, b = root / "writer.lock", root / "second.lock"
        run("check", a, "JCE_Lease_" + uuid.uuid4().hex)
        p = hold(a)
        run("try", a, 1)
        run("try", b, 0)
        out, err = p.communicate("\n", timeout=15)
        assert p.returncode == 0, (out, err)
        run("try", a, 0)
        p = hold(a)
        p.kill()
        p.communicate(timeout=15)
        run("try", a, 0)
        run("try", root / "missing" / "writer.lock", 2)
        run("try", root, 2)
        run("try", "relative.lock", 3)
    print("PASS real child contention, other-path, close/exit reacquire, threads, legacy lock", flush=True)
finally:
    for p in children:
        if p.poll() is None:
            p.kill()
            p.communicate(timeout=15)
