"""Local pilot policy checks using disposable test identities. Never log the payload."""
import hashlib
import json
import os
from pathlib import Path
import socket
import ssl
import subprocess
import sys
import tempfile
import time


def openssl(*args):
    subprocess.run(["openssl", *args], check=True, timeout=20,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def run(exe):
    launcher = [] if os.name == "nt" else ["wine"]
    window = subprocess.Popen(launcher + [str(Path(__file__).resolve().with_name("sample.exe"))],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        until = time.monotonic() + 50
        while not Path("owner.txt").is_file():
            if window.poll() is not None or time.monotonic() >= until:
                raise RuntimeError("sample not ready")
            time.sleep(0.2)
        hwnd, pid = map(int, Path("owner.txt").read_text().split())
        if hwnd <= 0 or pid <= 0:
            raise RuntimeError("invalid owner")
        check(exe, hwnd, pid)
        if window.poll() is not None:
            raise RuntimeError("sample stopped early")
    finally:
        if window.poll() is None:
            window.kill()
        window.wait(timeout=10)


def check(exe, hwnd, pid):
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=smoke-root", "-keyout", "ca.key", "-out", "ca.pem",
            "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign")
    for role in ("server", "client"):
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=" + role,
                "-keyout", role + ".key", "-out", role + ".csr")
        Path("ext").write_text("basicConstraints=critical,CA:FALSE\n"
                               "keyUsage=critical,digitalSignature\n"
                               "subjectAltName=DNS:smoke.test\n"
                               "extendedKeyUsage=" + role + "Auth\n", encoding="ascii")
        openssl("x509", "-req", "-in", role + ".csr", "-days", "1", "-CA", "ca.pem",
                "-CAkey", "ca.key", "-CAcreateserial", "-extfile", "ext", "-out", role + ".pem")
    der = ssl.PEM_cert_to_DER_cert(Path("client.pem").read_text())
    Path("roles.txt").write_text(hashlib.sha256(der).hexdigest() + " script\n", encoding="ascii")
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        endpoint = reserve.getsockname()
    args = ([] if os.name == "nt" else ["wine"]) + [
        str(exe), "--no-config", "--pilot-read-only", "--tls-port", str(endpoint[1]),
        "--tls-cert", "server.pem", "--tls-key", "server.key", "--tls-client-ca", "ca.pem",
        "--tls-client-allowlist", "roles.txt"]
    proc = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        until = time.monotonic() + 40
        while True:
            if proc.poll() is not None:
                raise RuntimeError("daemon stopped before readiness, exit " + str(proc.returncode))
            try:
                raw = socket.create_connection(endpoint, timeout=3)
                break
            except ConnectionRefusedError:
                if time.monotonic() > until:
                    raise TimeoutError("daemon readiness")
                time.sleep(0.2)
        raw.close()
        cli = Path(__file__).resolve().with_name("portable.exe" if os.name == "nt" else "portable")
        args = [str(cli), "-tcp", "127.0.0.1:" + str(endpoint[1]), "-ca", "ca.pem",
                "-cert", "client.pem", "-key", "client.key", "-server-name", "smoke.test"]
        for command in [["health"], ["top"], ["info", hex(hwnd)], ["status"], ["health"]]:
            p = subprocess.run(args + command, timeout=35, capture_output=True)
            name = command[0]
            if name == "status":
                if p.returncode != 1 or p.stdout:
                    raise RuntimeError("expected refusal")
                error = json.loads(p.stderr)
                if error.get("ok") is not False or error.get("error", {}).get("code") != "E_ACCESS_DENIED":
                    raise RuntimeError("wrong refusal")
                print("PASS correlated scope refusal")
                continue
            if p.returncode != 0 or p.stderr:
                raise RuntimeError("portable " + name + " failed")
            reply = json.loads(p.stdout)
            if reply.get("id") != "wi-portable-1" or reply.get("ok") is not True:
                raise RuntimeError("missing correlation")
            result = reply.get("result")
            if name == "top":
                if not isinstance(result, list) or sum(int(w["hwnd"], 0) == hwnd for w in result) != 1:
                    raise RuntimeError("sample not unique")
            elif name == "info":
                if (int(result["hwnd"], 0) != hwnd or result["pid"] != pid
                        or result["title"] != "WinInspect sample 73"):
                    raise RuntimeError("sample identity mismatch")
            elif not isinstance(result, dict):
                raise RuntimeError("missing health")
            print("PASS portable", name)
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait(timeout=10)


if __name__ == "__main__":
    exe = Path(sys.argv[1]).resolve(strict=True)
    old = Path.cwd()
    with tempfile.TemporaryDirectory() as work:
        try:
            os.chdir(work)
            run(exe)
        finally:
            os.chdir(old)
