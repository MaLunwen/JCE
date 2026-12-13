"""Distinct native processes/CWDs, real threaded IO, retained writer lease."""
import hashlib
import json
import pathlib
import queue
import subprocess
import sys
import threading
import time
import uuid

exe = pathlib.Path(sys.argv[1]).resolve()
output = pathlib.Path(sys.argv[2]).resolve()
output.mkdir(parents=True, exist_ok=True)
identity = uuid.uuid4().hex  # Explicit fixture input; production never generates IDs.
cwd_a = output / 'cwd-write'
cwd_b = output / 'cwd-read'
cwd_a.mkdir(exist_ok=True)
cwd_b.mkdir(exist_ok=True)
rows = []

def run(mode, cwd):
    started = time.monotonic()
    process = subprocess.Popen([str(exe), mode, identity], cwd=cwd,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        stdout, stderr = process.communicate(timeout=30)
    except subprocess.TimeoutExpired:
        process.kill(); stdout, stderr = process.communicate(timeout=10)
        raise RuntimeError('native case timed out: ' + mode)
    row = dict(mode=mode, pid=process.pid, cwd=str(cwd), exit=process.returncode,
        wall_seconds=time.monotonic() - started, stdout=stdout, stderr=stderr)
    rows.append(row)
    if process.returncode:
        raise RuntimeError(json.dumps(row))

def hold(mode, expected):
    process = subprocess.Popen([str(exe), mode, identity], cwd=cwd_a,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    ready = queue.Queue()
    reader = threading.Thread(target=lambda: ready.put(process.stdout.readline()), daemon=True)
    reader.start()
    try:
        line = ready.get(timeout=10).strip()
        if line != expected:
            raise RuntimeError('unexpected native owner readiness: ' + line)
        run('busy', cwd_b)
    finally:
        reader.join(timeout=1)
        try:
            stdout, stderr = process.communicate('\n', timeout=30)
        except subprocess.TimeoutExpired:
            process.kill(); stdout, stderr = process.communicate(timeout=10)
            raise RuntimeError('native holder timed out: ' + mode)
        rows.append(dict(mode=mode, pid=process.pid, cwd=str(cwd_a),
            ready=line if 'line' in locals() else '', exit=process.returncode,
            stdout=stdout, stderr=stderr))
        if process.returncode:
            raise RuntimeError(json.dumps(rows[-1]))

try:
    run('absent', cwd_a)
    run('write', cwd_a)
    run('read', cwd_b)
    hold('hold', 'READY')
    hold('gated', 'RETENTION_READY')
    run('read', cwd_b)
    receipt = dict(identity=identity, executable_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
        processes=rows, scope='Real worker-only Core calls; distinct CWDs/processes; writer lease survives running abort timeout; no Runtime/VM/App evidence')
    (output / 'receipt.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(receipt), flush=True)
except Exception:
    (output / 'failed.json').write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
    raise
