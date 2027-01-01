"""Local pilot policy checks using disposable test identities. Never log the payload."""
import hashlib
import json
import os
from pathlib import Path
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import time


def openssl(*args):
    subprocess.run(["openssl", *args], check=True, timeout=20,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def receive(peer):
    def exact(n):
        buf = bytearray()
        while len(buf) < n:
            chunk = peer.recv(n - len(buf))
            if not chunk:
                raise EOFError("short reply")
            buf.extend(chunk)
        return buf
    n, = struct.unpack("!I", exact(4))
    if not 0 < n <= 65536:
        raise ValueError("invalid frame size")
    return json.loads(exact(n))


def run(exe):
    launcher = [] if os.name == "nt" else ["wine"]
    window = subprocess.Popen(launcher + [str(exe.with_name("sample.exe"))],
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
        check(exe, hwnd, pid, window)
    finally:
        if window.poll() is None:
            window.kill()
        window.wait(timeout=10)


def issue():
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=smoke-root", "-keyout", "ca.key", "-out", "ca.pem",
            "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign")
    for role in ("server", "client", "replacement"):
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=" + role,
                "-keyout", role + ".key", "-out", role + ".csr")
        Path("ext").write_text("basicConstraints=critical,CA:FALSE\n"
                               "keyUsage=critical,digitalSignature\n"
                               "subjectAltName=DNS:smoke.test\n"
                               "extendedKeyUsage=" + ("server" if role == "server" else "client") + "Auth\n", encoding="ascii")
        openssl("x509", "-req", "-in", role + ".csr", "-days", "1", "-CA", "ca.pem",
                "-CAkey", "ca.key", "-CAcreateserial", "-extfile", "ext", "-out", role + ".pem")

def check(exe, hwnd, pid, window):
    issue()
    exercise(exe, hwnd, pid, "client")
    exercise(exe, hwnd, pid, "replacement", drift=True)
    exercise(exe, hwnd, pid, "replacement")
    print("PASS original replacement read access restored after restart")
    for src, dst in (("ca.pem", "previous.pem"), ("replacement.pem", "old.pem"),
                     ("replacement.key", "old.key")):
        Path(src).rename(dst)
    issue()
    if Path("previous.pem").read_bytes() == Path("ca.pem").read_bytes():
        raise RuntimeError("issuer unchanged")
    exercise(exe, hwnd, pid, "client", rollover=True, window=window)
    print("PASS issuer change and fresh identity recovery")


def check_issuer(raw, endpoint):
    stale = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    stale.minimum_version = stale.maximum_version = ssl.TLSVersion.TLSv1_3
    stale.load_verify_locations("previous.pem")
    stale.load_cert_chain("client.pem", "client.key")
    with raw:
        try:
            with stale.wrap_socket(raw, server_hostname="smoke.test"):
                raise RuntimeError("previous root accepted new server")
        except ssl.SSLCertVerificationError:
            print("PASS previous root refused new server")

    previous = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    previous.minimum_version = previous.maximum_version = ssl.TLSVersion.TLSv1_3
    previous.load_verify_locations("ca.pem")
    previous.load_cert_chain("old.pem", "old.key")
    with socket.create_connection(endpoint, timeout=5) as conn:
        try:
            with previous.wrap_socket(conn, server_hostname="smoke.test") as peer:
                if peer.recv(1):
                    raise RuntimeError("retired issuer received application data")
        except ssl.SSLError as exc:
            if exc.reason not in {"TLSV1_ALERT_UNKNOWN_CA", "SSLV3_ALERT_BAD_CERTIFICATE",
                                  "TLSV1_ALERT_DECRYPT_ERROR", "SSLV3_ALERT_CERTIFICATE_UNKNOWN"}:
                raise
            print("PASS previous client refused with TLS alert", exc.reason)
        else:
            raise RuntimeError("missing explicit certificate refusal")


def check_policy_change(peer, endpoint, ctx, proc):
    # Exercise content checks independently of size, on an admitted session.
    roles = Path("roles.txt")
    saved = roles.read_bytes()
    other = ssl.PEM_cert_to_DER_cert(Path("client.pem").read_text())
    changed = hashlib.sha256(other).hexdigest().encode("ascii") + saved[64:]
    if changed == saved or len(changed) != len(saved):
        raise RuntimeError("expected different policy of equal length")

    def replace(data):
        tmp = Path("roles.next")
        tmp.write_bytes(data)
        tmp.replace(roles)
        if roles.read_bytes() != data:
            raise RuntimeError("role readback mismatch")

    def require_close(stream):
        try:
            if stream.recv(1):
                raise RuntimeError("unexpected data after policy change")
        except (ConnectionResetError, ssl.SSLEOFError):
            pass
        if proc.poll() is not None:
            raise RuntimeError("listener exited on policy change")

    replace(changed)
    data = json.dumps({"id": "after-change", "method": "daemon.health",
                       "params": {"protocol_version": "0.4.0"}}).encode()
    peer.sendall(struct.pack("!I", len(data)) + data)
    require_close(peer)
    print("PASS open connection closed on next read after equal-size role change")
    replace(saved)
    with socket.create_connection(endpoint, timeout=5) as raw:
        with ctx.wrap_socket(raw, server_hostname="smoke.test") as retry:
            require_close(retry)
    print("PASS restoring policy bytes did not reopen admission before restart")


def check_target_loss(peer, window, hwnd, pid):
    def call(rid, method, **extra):
        data = json.dumps({"id": rid, "method": method,
                           "params": {"protocol_version": "0.4.0", **extra}}).encode()
        peer.sendall(struct.pack("!I", len(data)) + data)
        reply = receive(peer)
        if reply.get("id") != rid:
            raise RuntimeError("uncorrelated response")
        return reply

    def listed(rid, target, count):
        reply = call(rid, "window.listTop")
        if reply.get("ok") is not True or not isinstance(reply.get("result"), list):
            raise RuntimeError("missing window observation")
        if sum(int(w["hwnd"], 0) == target for w in reply["result"]) != count:
            raise RuntimeError("window membership mismatch")

    if window.poll() is not None:
        raise RuntimeError("sample stopped early")
    window.kill()
    window.wait(timeout=10)
    listed("gone", hwnd, 0)
    stale = call("old", "window.getInfo", hwnd=hex(hwnd))
    if (stale.get("ok") is not False or "result" in stale
            or stale.get("error", {}).get("code") != "E_BAD_HWND"):
        raise RuntimeError("expected rejection of closed window")
    print("PASS exited sample absent and stale handle refused", flush=True)

    Path("owner.txt").unlink()
    second = subprocess.Popen(window.args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        until = time.monotonic() + 15
        while not Path("owner.txt").is_file():
            if second.poll() is not None or time.monotonic() >= until:
                raise RuntimeError("replacement unavailable")
            time.sleep(.1)
        handle, owner = map(int, Path("owner.txt").read_text().split())
        if handle <= 0 or owner <= 0 or owner == pid or (os.name == "nt" and owner != second.pid):
            raise RuntimeError("replacement ownership")
        listed("new-list", handle, 1)
        reply = call("new-detail", "window.getInfo", hwnd=hex(handle))
        info = reply.get("result")
        if (reply.get("ok") is not True or not isinstance(info, dict)
                or int(info["hwnd"], 0) != handle or info.get("pid") != owner
                or info.get("title") != "WinInspect sample 73" or second.poll() is not None):
            raise RuntimeError("replacement identity mismatch")
        print("PASS same-title replacement owner verified on original session",
              "handle reused" if handle == hwnd else "distinct handle")
    finally:
        if second.poll() is None:
            second.kill()
        second.wait(timeout=10)


def check_overlapping_clients(peer, endpoint, hwnd, pid):
    """Two admitted read-only clients overlap; never exercise a real desktop action."""
    def send(stream, rid, method, **extra):
        data = json.dumps({"id": rid, "method": method,
                           "params": {"protocol_version": "0.4.0", **extra}}).encode()
        stream.sendall(struct.pack("!I", len(data)) + data)

    def accepted(stream, rid):
        reply = receive(stream)
        if reply.get("id") != rid or reply.get("ok") is not True:
            raise RuntimeError("expected correlated read success")
        result = reply.get("result")
        if not isinstance(result, dict):
            raise RuntimeError("missing read result")
        return result

    def denied(stream, rid):
        reply = receive(stream)
        if (reply.get("id") != rid or reply.get("ok") is not False
                or "result" in reply or reply.get("error", {}).get("code") != "E_ACCESS_DENIED"):
            raise RuntimeError("expected correlated scoped denial")

    def owned(info):
        if (int(info["hwnd"], 0) != hwnd or info.get("pid") != pid
                or info.get("title") != "WinInspect sample 73"):
            raise RuntimeError("overlapping client owner mismatch")

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_3
    ctx.load_verify_locations("ca.pem")
    ctx.load_cert_chain("replacement.pem", "replacement.key")
    with socket.create_connection(endpoint, timeout=5) as raw:
        with ctx.wrap_socket(raw, server_hostname="smoke.test") as other:
            hello = receive(other)
            if hello.get("type") != "hello" or hello.get("version") != "0.4.0":
                raise RuntimeError("unexpected second client hello")
            # Deliberately reuse an ID on separate sockets; send both first.
            send(peer, "overlap", "window.getInfo", hwnd=hex(hwnd))
            send(other, "overlap", "window.getInfo", hwnd=hex(hwnd))
            owned(accepted(peer, "overlap"))
            owned(accepted(other, "overlap"))
            send(other, "denial", "fixture.outOfScope")
            send(peer, "denial", "daemon.health")
            denied(other, "denial")
            accepted(peer, "denial")
            send(other, "recover", "daemon.health")
            accepted(other, "recover")
            send(peer, "bad-session", "daemon.health", session_id="")
            send(other, "bad-session", "daemon.health")
            denied(peer, "bad-session")
            accepted(other, "bad-session")
            print("PASS two overlapping certificate identities and per-socket denial/recovery", flush=True)
    send(peer, "after-close", "daemon.health")
    accepted(peer, "after-close")
    with socket.create_connection(endpoint, timeout=5) as raw:
        with ctx.wrap_socket(raw, server_hostname="smoke.test") as other:
            hello = receive(other)
            if hello.get("type") != "hello" or hello.get("version") != "0.4.0":
                raise RuntimeError("unexpected reconnected client hello")
            send(peer, "reopen", "daemon.health")
            send(other, "reopen", "window.getInfo", hwnd=hex(hwnd))
            accepted(peer, "reopen")
            owned(accepted(other, "reopen"))
    send(peer, "final-health", "daemon.health")
    accepted(peer, "final-health")
    print("PASS first connection survived peer close and certificate reconnect", flush=True)


def check_pending_handshake(peer, endpoint, ctx):
    """Single idle, uncompleted loopback handshake must not block an admitted read."""
    def health(stream, rid):
        data = json.dumps({"id": rid, "method": "daemon.health",
                           "params": {"protocol_version": "0.4.0"}}).encode()
        stream.sendall(struct.pack("!I", len(data)) + data)
        reply = receive(stream)
        if (reply.get("id") != rid or reply.get("ok") is not True
                or not isinstance(reply.get("result"), dict)):
            raise RuntimeError("expected correlated health while qualifying handshake")

    def fresh_read(rid):
        with socket.create_connection(endpoint, timeout=5) as raw:
            with ctx.wrap_socket(raw, server_hostname="smoke.test") as other:
                hello = receive(other)
                if hello.get("type") != "hello" or hello.get("version") != "0.4.0":
                    raise RuntimeError("unexpected admitted hello")
                health(other, rid)

    def pending(raw):
        raw.settimeout(.2)
        try:
            raw.recv(1)
        except socket.timeout:
            return
        raise RuntimeError("idle handshake not pending through read")

    with socket.create_connection(endpoint, timeout=5) as idle:
        started = time.monotonic()
        pending(idle)
        fresh_read("pending-admitted")
        pending(idle)
        overlap_ms = round((time.monotonic() - started) * 1000)
        health(peer, "pending-existing")
        print("PASS admitted read completed while one idle handshake remained pending",
              "elapsed_ms", overlap_ms, flush=True)
        # Published source describes a 5-second handshake budget. Allow bounded
        # scheduling/observation slack, never an unbounded wait.
        remaining = 8.0 - (time.monotonic() - started)
        if remaining <= 0:
            raise RuntimeError("handshake observation exceeded budget before closure")
        idle.settimeout(remaining)
        try:
            if idle.recv(1):
                raise RuntimeError("unexpected data on unauthenticated idle socket")
        except ConnectionResetError:
            pass
        except socket.timeout as exc:
            raise RuntimeError("idle handshake did not close within observation budget") from exc
        elapsed_ms = round((time.monotonic() - started) * 1000)
        if elapsed_ms > 8000:
            raise RuntimeError("idle handshake closure exceeded observation budget")
        print("PASS idle handshake closed without application data",
              "elapsed_ms", elapsed_ms, flush=True)
    health(peer, "pending-after-close")
    fresh_read("pending-fresh")
    print("PASS existing and fresh reads after pending handshake retired", flush=True)


def exercise(exe, hwnd, pid, identity, rollover=False, drift=False, window=None):
    der = ssl.PEM_cert_to_DER_cert(Path(identity + ".pem").read_text())
    Path("roles.txt").write_text(hashlib.sha256(der).hexdigest() + " script\n", encoding="ascii")
    if rollover:
        # Keep the prior leaf on the disposable list to isolate issuer validation.
        old_der = ssl.PEM_cert_to_DER_cert(Path("old.pem").read_text())
        second_der = ssl.PEM_cert_to_DER_cert(Path("replacement.pem").read_text())
        if second_der in (der, old_der):
            raise RuntimeError("expected distinct second certificate")
        with Path("roles.txt").open("a", encoding="ascii") as roles:
            roles.write(hashlib.sha256(old_der).hexdigest() + " script\n")
            roles.write(hashlib.sha256(second_der).hexdigest() + " script\n")
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_3
    ctx.load_verify_locations("ca.pem")
    ctx.load_cert_chain(identity + ".pem", identity + ".key")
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
        if rollover:
            check_issuer(raw, endpoint)
            if proc.poll() is not None:
                raise RuntimeError("listener exited after refusal")
            raw = socket.create_connection(endpoint, timeout=5)
        if identity == "replacement":
            old = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
            old.minimum_version = old.maximum_version = ssl.TLSVersion.TLSv1_3
            old.load_verify_locations("ca.pem")
            old.load_cert_chain("client.pem", "client.key")
            with raw, old.wrap_socket(raw, server_hostname="smoke.test") as retired:
                try:
                    if retired.recv(1):
                        raise RuntimeError("retired client received application data")
                except (ConnectionResetError, ssl.SSLEOFError):
                    pass
            if proc.poll() is not None:
                raise RuntimeError("listener exited")
            print("PASS retired same-CA client closed before hello")
            raw = socket.create_connection(endpoint, timeout=3)
        with raw, ctx.wrap_socket(raw, server_hostname="smoke.test") as peer:
            hello = receive(peer)
            if hello.get("type") != "hello" or hello.get("version") != "0.4.0":
                raise ValueError("unexpected hello")
            for i, (method, extra, allowed) in enumerate([
                    ("daemon.health", {}, True),
                    ("daemon.identity", {}, True),
                    ("daemon.capabilities", {}, True),
                    ("window.getInfo", {"hwnd": hex(hwnd)}, True),
                    ("window.listTop", {}, True),
                    ("daemon.health", {"session_id": ""}, False),
                    ("fixture.outOfScope", {}, False),
                    ("daemon.health", {}, True)]):
                rid = "fixture-" + str(i)
                data = json.dumps({"id": rid, "method": method,
                                   "params": {"protocol_version": "0.4.0", **extra}}).encode()
                peer.sendall(struct.pack("!I", len(data)) + data)
                reply = receive(peer)
                if reply.get("id") != rid or reply.get("ok") is not allowed:
                    raise ValueError("unexpected status or correlation at " + rid)
                if allowed:
                    result = reply.get("result")
                    if method == "window.listTop":
                        if not isinstance(result, list):
                            raise ValueError("list result type " + type(result).__name__)
                        hits = sum(int(item["hwnd"], 0) == hwnd for item in result)
                        if hits != 1:
                            raise ValueError(f"owned match count {hits}, empty={not result}")
                    elif method == "window.getInfo":
                        if (not isinstance(result, dict) or int(result["hwnd"], 0) != hwnd
                                or result.get("pid") != pid
                                or result.get("title") != "WinInspect sample 73"):
                            raise ValueError("owner mismatch")
                    elif not isinstance(result, dict):
                        raise ValueError("missing result at " + rid)
                elif reply.get("error", {}).get("code") != "E_ACCESS_DENIED" or "result" in reply:
                    raise ValueError("expected scoped denial at " + rid)
                print("PASS", identity, rid, method, "allowed" if allowed else "denied")
            if window is not None:
                check_overlapping_clients(peer, endpoint, hwnd, pid)
                check_pending_handshake(peer, endpoint, ctx)
                check_target_loss(peer, window, hwnd, pid)
            if drift:
                check_policy_change(peer, endpoint, ctx, proc)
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
