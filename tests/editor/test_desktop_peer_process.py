"""Four concurrent open requests and a rejected batch, all using real local processes."""
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

def main():
    probe = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="jce-peer-") as tmp:
        profile = Path(tmp)
        def command(mode, label, folder=profile):
            return [probe, mode, str(folder), "-", label]
        distinct = profile / "other-profile"
        distinct.mkdir()
        def identity(folder):
            return subprocess.check_output(command("identity", "-", folder), text=True).strip()
        assert identity(profile) == identity(distinct / "..")
        assert identity(profile) != identity(distinct)
        # A prior crashed session must never dispatch an old request after relaunch.
        session = ctypes.c_uint32(0)
        if os.name == "nt":
            assert ctypes.windll.kernel32.ProcessIdToSessionId(os.getpid(), ctypes.byref(session))
        inbox = profile / ("desktop-open-" + str(session.value))
        inbox.mkdir(mode=0o700)
        # A different login of this same user shares the profile but owns a
        # separate Local mutex, owner and pending files. Preserve that session.
        other = profile / ("desktop-open-" + str(session.value + 1))
        other.mkdir(mode=0o700)
        (other / "owner").write_text("b" * 32)
        other_request = other / ("b"*32 + "-" + "e"*32 + ".req")
        other_request.write_bytes(b"/foreign-session\0")
        stale = inbox / ("a"*32 + "-" + "c"*32 + ".req")
        stale.write_bytes(b"/stale\0")
        (inbox / "owner").write_text("a"*32)
        server = subprocess.Popen(command("receive", "unused"))
        second = subprocess.Popen(command("receive", "unused", distinct))
        try:
            for _ in range(500):
                owner = inbox / "owner"
                if owner.exists() and owner.read_bytes() not in (b"",b"a"*32): break
                if server.poll() is not None: raise RuntimeError("Owner exited before publication")
                time.sleep(.02)
            assert not stale.exists() and owner.exists(), "Owner failed to retire previous session"
            args = [f"file {i}.txt" for i in range(4)]
            clients = [subprocess.Popen(command("send", name)) for name in args]
            assert [p.wait(timeout=25) for p in clients] == [0]*len(args)
            subprocess.run(command("reject", "unused"), check=True, timeout=25)
            subprocess.run(command("send", "two.txt", distinct), check=True, timeout=25)
            assert (distinct / "received").read_text(encoding="utf-8").splitlines() == [str(distinct) + "/two.txt"]
            found=(profile/"received").read_text(encoding="utf-8").splitlines()
            assert sorted(found) == sorted(str(profile)+"/"+name for name in args)
            assert sorted(p.name for p in inbox.iterdir()) == ["owner"]
            if os.name != "nt": assert inbox.stat().st_mode & 0o077 == 0
        finally:
            (profile/"stop").touch()
            (distinct/"stop").touch()
            assert second.wait(timeout=10) == 0
            assert server.wait(timeout=10) == 0
        assert not list(inbox.iterdir())
        assert (other / "owner").read_text() == "b" * 32
        assert other_request.read_bytes() == b"/foreign-session\0"
    print("PASS: four concurrent batches delivered once; rejection acknowledged; retired session cleanup and other-session isolation verified")


if __name__ == "__main__":
    main()
