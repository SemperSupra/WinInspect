"""Install disposable client packages and check only a synthetic loopback peer."""
import json
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

root = Path(__file__).resolve().parents[1]
src = root / "source" / "clients"
npm = shutil.which("npm.cmd" if os.name == "nt" else "npm")


def call(cwd, *args):
    subprocess.run(args, cwd=cwd, check=True, timeout=180)


def exchange(listener, mode):
    with listener.accept()[0] as peer:
        peer.settimeout(8)

        def frame(value):
            raw = json.dumps(value).encode()
            peer.sendall(struct.pack("!I", len(raw)) + raw)

        def read(n):
            data = bytearray()
            while len(data) < n:
                part = peer.recv(n - len(data))
                if not part:
                    raise EOFError
                data.extend(part)
            return data

        hello = {"type": "hello", "version": "0.4.0"}
        if mode == "nonce":
            frame(dict(hello, nonce="synthetic"))
            try:
                assert peer.recv(1) == b"", "unexpected dispatch"
            except ConnectionResetError:
                pass
            return
        frame(hello)
        size, = struct.unpack("!I", read(4))
        assert 0 < size <= 4096
        req = json.loads(read(size))
        assert req["method"] == "daemon.health"
        assert req["params"]["protocol_version"] == "0.4.0"
        frame({"id": req["id"], "ok": True, "result": {"sample": 73}})


def test(work, kind, mode):
    with socket.socket() as listener, ThreadPoolExecutor(1) as pool:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(15)
        port = listener.getsockname()[1]
        future = pool.submit(exchange, listener, mode)
        if kind == "python":
            from wininspect import Client
            try:
                app = Client(port=port)
            except ConnectionError:
                if mode != "nonce":
                    raise
            else:
                try:
                    assert mode == "health"
                    assert app.health()["result"]["sample"] == 73
                finally:
                    app.close()
        else:
            subprocess.run(["node", "host.mjs", kind, str(port), mode],
                           cwd=work, timeout=30, check=True)
        future.result()
        print("PASS", kind, mode, flush=True)


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("assertions required")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        call(work, sys.executable, "-m", "pip", "install", "--no-deps", "--no-build-isolation",
             "--target", str(work), str(src / "sdk-python"))
        sys.path.insert(0, str(work))
        for mode in ("health", "nonce"):
            test(work, "python", mode)
        for package in ("sdk-typescript", "mcp"):
            directory = src / package
            call(directory, npm, "ci", "--ignore-scripts", "--no-audit", "--no-fund")
            call(directory, npm, "run", "build")
            call(directory, npm, "pack", "--ignore-scripts", "--pack-destination", str(work))
        (work / "package.json").write_text('{"private":true}')
        version = json.loads((src / "mcp/package-lock.json").read_text(encoding="utf-8"))[
            "packages"]["node_modules/@modelcontextprotocol/sdk"]["version"]
        call(work, npm, "install", "--ignore-scripts", "--no-audit", "--no-fund",
             "@modelcontextprotocol/sdk@" + version, *sorted(work.glob("*.tgz")))
        shutil.copy(root / "scripts" / "host.mjs", work)
        launcher = work / "node_modules" / ".bin" / ("wininspect-mcp.cmd" if os.name == "nt" else "wininspect-mcp")
        for arg in ("--version", "--help"):
            call(work, launcher, arg)
        for kind in ("sdk", "mcp"):
            for mode in ("health", "nonce"):
                test(work, kind, mode)
