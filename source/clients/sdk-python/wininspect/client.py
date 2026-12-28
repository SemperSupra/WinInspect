"""WinInspect RPC client — TCP, HTTP, and WebSocket transports."""

from __future__ import annotations

import json
import socket
import struct
import base64
import threading
import logging
import time
import ipaddress
import ssl
from enum import Enum
from typing import Any, Optional

from .wire_json import strict_loads
from .legacy_events import legacy_events, LegacyEventError
from .http_deadline import request_bytes

logger = logging.getLogger(__name__)
WININSPECT_WIRE_VERSION = "0.4.0"
MAX_WIRE_FRAME = 10 * 1024 * 1024


class ControllerType(str, Enum):
    """Control state types matching the daemon's ControllerType."""
    NONE = "none"
    HUMAN = "human"
    AGENT = "agent"
    SCRIPT = "script"


class WinInspectError(Exception):
    """Local validation, daemon-reported error, or uncertain RPC outcome.

    ``parameter`` identifies a locally invalid argument without echoing its
    value. An error code is not permission to replay an action.
    ``data`` retains optional daemon evidence without changing failure status.
    """
    def __init__(self, code: str, message: str, *, parameter: Optional[str] = None,
                 data: Any = None):
        self.code = code
        self.message = message
        self.parameter = parameter
        self.data = data
        super().__init__(f"[{code}] {message}")


def _invalid_argument(parameter: str, requirement: str) -> WinInspectError:
    return WinInspectError("E_INVALID_ARGUMENT", f"{parameter}: {requirement}",
                           parameter=parameter)


def _signed_coordinate(parameter: str, value: Any) -> None:
    if type(value) is not int or not -2147483648 <= value <= 2147483647:
        raise _invalid_argument(parameter, "expected a signed 32-bit integer")


class Client:
    """Client for a WinInspect daemon.

    Supports TCP (native protocol), HTTP (REST API),
    and WebSocket (event streaming) transports.

    Args:
        transport: One of "tcp", "http", "https", "ws", "wss" (WebSocket for events only)
        host: Daemon hostname or IP
        port: Daemon port (default: 1985 for TCP, 8088 for HTTP)
        token: Bearer token for HTTP auth
        connect_timeout: TCP call or HTTP exchange network-I/O budget in seconds;
            synchronous system name resolution is not preemptible
        ca_file: Optional HTTPS CA bundle; hostname and certificate verification remain enabled
    """

    def __init__(
        self,
        transport: str = "tcp",
        host: str = "127.0.0.1",
        port: Optional[int] = None,
        token: str = "",
        connect_timeout: float = 5.0,
        ca_file: Optional[str] = None,
    ):
        # Validate configuration before opening a socket. Keep credentials and
        # supplied values out of diagnostics so errors are safe to display.
        if transport not in ("tcp", "http", "https", "ws", "wss"):
            raise _invalid_argument("transport", "expected tcp, http, https, ws or wss")
        if (not isinstance(host, str) or not host
                or any(c in host for c in "/\\@?#\r\n\t ")
                or any(ord(c) < 32 or ord(c) == 127 for c in host)):
            raise _invalid_argument("host", "expected a hostname or numeric IP address")
        if port is not None and (type(port) is not int or not 1 <= port <= 65535):
            raise _invalid_argument("port", "expected an integer from 1 through 65535")
        if (type(connect_timeout) not in (int, float)
                or not 0 < connect_timeout <= threading.TIMEOUT_MAX):
            raise _invalid_argument("connect_timeout", "expected positive seconds within the platform timeout range")
        if (not isinstance(token, str)
                or any(ord(c) < 32 or ord(c) == 127 for c in token)):
            raise _invalid_argument("token", "expected a string without control characters")
        if ca_file is not None and (not isinstance(ca_file, str) or not ca_file):
            raise _invalid_argument("ca_file", "expected a nonempty path string or None")
        self.transport = transport
        self.host = host
        self.token = token
        self.ca_file = ca_file
        self.connect_timeout = float(connect_timeout)
        self._sock: Optional[socket.socket] = None
        self._req_id = 0
        self._lock = threading.RLock()

        if port is None:
            self.port = {"tcp": 1985, "http": 8088, "https": 8443, "ws": 8088, "wss": 8443}.get(transport, 1985)
        else:
            self.port = port

        self._connect()

    # ── Connection Management ──────────────────────────────────────────────

    def _connect(self) -> None:
        """Establish connection to the daemon."""
        if self.transport == "tcp":
            self._connect_tcp()
        elif self.transport in ("http", "https", "ws", "wss"):
            self._http_port = self.port
        else:
            raise ValueError(f"Unknown transport: {self.transport}")

    def _connect_tcp(self) -> None:
        """Bound TCP connection and the full hello to one deadline."""
        deadline = time.monotonic() + self.connect_timeout
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            self._set_deadline(deadline)
            self._sock.connect((self.host, self.port))
            msg_len = struct.unpack("!I", self._recv_all(4, deadline))[0]
            if not 0 < msg_len <= MAX_WIRE_FRAME:
                raise ConnectionError("WinInspect handshake frame exceeds protocol limit")
            challenge = strict_loads(self._recv_all(msg_len, deadline))
            if (not isinstance(challenge, dict)
                    or challenge.get("type") != "hello"
                    or challenge.get("version") != WININSPECT_WIRE_VERSION):
                raise ConnectionError("WinInspect daemon protocol hello mismatch")
            if "nonce" in challenge:
                raise ConnectionError("WinInspect authenticated hello unsupported by this SDK")
        except (OSError, ValueError) as exc:
            self.close()
            raise ConnectionError("WinInspect hello failed") from exc

    def _set_deadline(self, deadline: float) -> None:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("WinInspect RPC deadline exceeded")
        if self._sock is None:
            raise ConnectionError("Not connected")
        self._sock.settimeout(remaining)

    def _recv_all(self, n: int, deadline: float) -> bytes:
        """Read exactly n bytes before the shared absolute deadline."""
        buf = bytearray()
        while len(buf) < n:
            self._set_deadline(deadline)
            chunk = self._sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("Connection closed")
            buf.extend(chunk)
        return bytes(buf)

    def close(self) -> None:
        """Close only after the current bounded RPC releases its ownership."""
        with self._lock:
            sock, self._sock = self._sock, None
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass

    def __enter__(self) -> "Client":
        return self

    def __exit__(self, *args) -> None:
        self.close()

    # ── RPC Calls ──────────────────────────────────────────────────────────

    def call(self, method: str, **params: Any) -> dict:
        """Call an RPC method on the daemon.

        Args:
            method: The RPC method name (e.g. "window.listTop")
            **params: Method parameters as keyword arguments

        Returns:
            The response dict with keys "ok", "result", etc.

        Raises:
            WinInspectError: Local validation, daemon error, or uncertain outcome.
                E_OUTCOME_UNKNOWN requires observation before considering a retry.
            ConnectionError: If the connection is lost
        """
        if (not isinstance(method, str) or not method
                or any(c.isspace() or ord(c) < 32 or ord(c) == 127 for c in method)):
            raise _invalid_argument("method", "expected a nonempty RPC method name without whitespace")
        with self._lock:
            self._req_id += 1
            req_id = f"py-{self._req_id}"

            # One request owns the stream until its correlated response.
            if self.transport == "tcp":
                return self._call_tcp(method, params, req_id)
            elif self.transport in ("http", "https"):
                return self._call_http(method, params, req_id)
            else:
                raise ValueError(f"Cannot make RPC calls over {self.transport} transport")

    def _call_tcp(self, method: str, params: dict, req_id: str) -> dict:
        """TCP RPC: frame-level protocol."""
        if not self._sock:
            raise ConnectionError("Not connected")

        # First-request negotiation is a *params* member in the native
        # request_handler. A top-level protocol_version was silently ignored.
        wire_params = {**params, "protocol_version": WININSPECT_WIRE_VERSION}
        try:
            raw_request = json.dumps({
                "id": req_id,
                "method": method,
                "params": wire_params,
            }, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode("utf-8")
        except (ValueError, TypeError, RecursionError) as exc:
            raise WinInspectError("E_NOT_DISPATCHED", "Request is not valid JSON") from None
        if len(raw_request) > MAX_WIRE_FRAME:
            raise ValueError("WinInspect request exceeds protocol limit")
        deadline = time.monotonic() + self.connect_timeout
        self._set_deadline(deadline)
        # Once sending starts, a failed read/write does not prove nonexecution.
        try:
            self._sock.sendall(struct.pack("!I", len(raw_request)) + raw_request)
            resp_len = struct.unpack("!I", self._recv_all(4, deadline))[0]
            if (resp_len & 0x80000000) or not 0 < resp_len <= MAX_WIRE_FRAME:
                raise ConnectionError("WinInspect response framing unsupported or over limit")
            response = strict_loads(self._recv_all(resp_len, deadline))
            if (not isinstance(response, dict)
                    or response.get("id") != req_id
                    or type(response.get("ok")) is not bool
                    or (response["ok"] is True and "result" not in response)):
                raise ConnectionError("WinInspect response correlation or shape invalid")
            if response["ok"] is False:
                error = response.get("error")
                if (not isinstance(error, dict)
                        or not isinstance(error.get("code"), str) or not error["code"]
                        or not isinstance(error.get("message"), str)):
                    raise ConnectionError("WinInspect error response shape invalid")
        except (OSError, ValueError) as exc:
            self.close()
            raise WinInspectError("E_OUTCOME_UNKNOWN",
                                  "RPC outcome unknown; verify before retrying") from exc

        if response["ok"] is False:
            error = response["error"]
            raise WinInspectError(error["code"], error["message"], data=error.get("data"))
        return response

    def _call_http(self, method: str, params: dict, req_id: str) -> dict:
        """Exact REST route contract; never forward credentials on redirects."""
        import http.client

        routes = {
            "window.listTop": ("GET", "/api/v1/windows", set(), set()),
            "daemon.health": ("GET", "/api/v1/health", set(), set()),
            "daemon.identity": ("GET", "/api/v1/identity", set(), set()),
            "daemon.capabilities": ("GET", "/api/v1/capabilities", set(), set()),
            "process.list": ("GET", "/api/v1/processes", set(), set()),
            "input.mouseClick": ("POST", "/api/v1/click", {"x", "y"}, {"button"}),
            "input.text": ("POST", "/api/v1/type", {"text"}, set()),
            "input.hotkey": ("POST", "/api/v1/hotkey", {"keys"}, set()),
            "process.execute": ("POST", "/api/v1/exec", {"command"}, {"args"}),
        }
        route = routes.get(method)
        if route is None:
            # The current server drops capture region parameters and has no
            # generic RPC endpoint. Do not misrepresent an unsupported call.
            raise WinInspectError("E_UNSUPPORTED_TRANSPORT",
                                  "Method has no qualified REST route")
        verb, path, required, optional = route
        if not required <= params.keys() or not params.keys() <= required | optional:
            raise WinInspectError("E_INVALID_ARGUMENT", "Arguments do not match REST route")
        for key, value in params.items():
            if key in ("x", "y"):
                if type(value) is not int or not -2147483648 <= value <= 2147483647:
                    raise WinInspectError("E_INVALID_ARGUMENT", "Coordinate must be a signed 32-bit integer")
            elif key == "button":
                if type(value) is not int or value not in (0, 1, 2):
                    raise WinInspectError("E_INVALID_ARGUMENT", "Invalid mouse button")
            elif not isinstance(value, str):
                raise WinInspectError("E_INVALID_ARGUMENT", "Expected string argument")
        if any(c in self.host for c in "/\\@?#\r\n\t ") or not self.host:
            raise WinInspectError("E_INVALID_ARGUMENT", "Invalid daemon host")
        try:
            ip = ipaddress.ip_address(self.host)
        except ValueError:
            ip = None
        if self.transport == "http" and (ip is None or not ip.is_loopback):
            raise WinInspectError("E_NOT_DISPATCHED", "Use verified HTTPS outside numeric loopback")
        if ":" in self.host and (ip is None or ip.version != 6):
            raise WinInspectError("E_INVALID_ARGUMENT", "Invalid daemon host")
        try:
            data = json.dumps(params, allow_nan=False).encode("utf-8") if verb == "POST" else None
        except (ValueError, TypeError) as exc:
            raise WinInspectError("E_INVALID_ARGUMENT", "Arguments not JSON serializable") from exc
        if data is not None and len(data) > MAX_WIRE_FRAME:
            raise WinInspectError("E_INVALID_ARGUMENT", "Request exceeds size limit")
        headers = {"Content-Type": "application/json", "Connection": "close"}
        if self.token:
            headers["Authorization"] = f"Bearer {self.token}"

        # Explicit direct endpoint, not ambient HTTP_PROXY/HTTPS_PROXY.
        context = None
        if self.transport == "https":
            try:
                context = ssl.create_default_context(cafile=self.ca_file)
            except (OSError, ValueError) as exc:
                raise WinInspectError("E_NOT_DISPATCHED", "Cannot initialize HTTPS trust") from exc

        try:
            code, raw = request_bytes(self.host, self.port, verb, path, data,
                                      headers, self.connect_timeout,
                                      MAX_WIRE_FRAME, context)
            # Only a correlated daemon envelope proves a backend refusal.
            # HTTP 401/403 are admission denial; redirect is never followed.
            if code in (401, 403, 404) or 300 <= code < 400:
                raise WinInspectError(f"HTTP_{code}", "HTTP admission or route rejected") from None
            if not 200 <= code < 300:
                raise WinInspectError("E_OUTCOME_UNKNOWN",
                                      f"HTTP {code}; verify before retrying") from None
            response = strict_loads(raw)
        except (OSError, ValueError, http.client.HTTPException) as exc:
            raise WinInspectError("E_OUTCOME_UNKNOWN",
                                  "REST outcome unknown; verify before retrying") from None

        # The daemon uses one fixed http-1 ID per independent HTTP request.
        if (not isinstance(response, dict) or response.get("id") != "http-1"
                or type(response.get("ok")) is not bool):
            raise WinInspectError("E_OUTCOME_UNKNOWN", "Invalid REST response; verify before retrying")
        if response["ok"] is False:
            code = response.get("error_code")
            message = response.get("error_message")
            if (not isinstance(code, str) or not code
                    or (message is not None and not isinstance(message, str))):
                raise WinInspectError("E_OUTCOME_UNKNOWN", "Invalid REST error response; verify before retrying")
            raise WinInspectError(code, message if message is not None else "Daemon rejected request",
                                  data=response.get("error_data"))
        if "result" not in response:
            raise WinInspectError("E_OUTCOME_UNKNOWN", "Missing REST result; verify before retrying")
        return response

    # ── Convenience Methods ────────────────────────────────────────────────

    def list_windows(self) -> list:
        """List all top-level windows."""
        result = self.call("window.listTop").get("result")
        if not isinstance(result, list) or any(not isinstance(row, dict)
                or not isinstance(row.get("hwnd"), str) for row in result):
            raise WinInspectError("E_INVALID_RESPONSE", "Invalid window list")
        return result

    def capture_screen(self, left=0, top=0, right=1920, bottom=1080) -> bytes:
        """Capture the screen and return raw BMP bytes."""
        for name, value in (("left", left), ("top", top), ("right", right), ("bottom", bottom)):
            _signed_coordinate(name, value)
        if right <= left:
            raise _invalid_argument("right", "must be greater than left")
        if bottom <= top:
            raise _invalid_argument("bottom", "must be greater than top")
        result = self.call("screen.capture", left=left, top=top, right=right, bottom=bottom)
        payload = result.get("result")
        if not isinstance(payload, dict) or not isinstance(payload.get("data_b64"), str):
            raise WinInspectError("E_INVALID_RESPONSE", "Missing capture data")
        try:
            data = base64.b64decode(payload["data_b64"], validate=True)
        except ValueError as exc:
            raise WinInspectError("E_INVALID_RESPONSE", "Malformed capture data") from exc
        if not data:
            raise WinInspectError("E_INVALID_RESPONSE", "Empty capture data")
        return data

    def click(self, x: int, y: int, button: int = 0) -> dict:
        """Request a click; inspect result.sent and verify the target outcome."""
        _signed_coordinate("x", x)
        _signed_coordinate("y", y)
        if type(button) is not int or button not in (0, 1, 2):
            raise _invalid_argument("button", "expected 0 (left), 1 (right) or 2 (middle)")
        return self.call("input.mouseClick", x=x, y=y, button=button)

    def type_text(self, text: str) -> dict:
        """Request text input; the response alone does not prove target state."""
        if not isinstance(text, str):
            raise _invalid_argument("text", "expected a string")
        return self.call("input.text", text=text)

    def hotkey(self, keys: str) -> dict:
        """Send a hotkey combination."""
        if not isinstance(keys, str) or not keys:
            raise _invalid_argument("keys", "expected a nonempty hotkey string")
        return self.call("input.hotkey", keys=keys)

    def health(self) -> dict:
        """Get daemon health status."""
        return self.call("daemon.health")

    def identity(self) -> dict:
        """Get daemon identity."""
        return self.call("daemon.identity")

    # ── Control Methods ──────────────────────────────────────────────────

    def take_control(self, controller: ControllerType, id: str = "") -> dict:
        """Take control of the daemon."""
        return self.call("control.take", controller=controller.value, id=id)

    def release_control(self, controller: ControllerType, id: str = "") -> dict:
        """Release control."""
        return self.call("control.release", controller=controller.value, id=id)

    def control_status(self) -> dict:
        """Get current control state."""
        return self.call("control.status")

    # ── Session Recording ────────────────────────────────────────────────

    def start_recording(self, output_path: str = "session.wisession",
                        interval_ms: int = 1000, max_frames: int = 0) -> dict:
        """Start a daemon-side session recording."""
        return self.call(
            "daemon.session.startRecording",
            output_path=output_path,
            interval_ms=interval_ms,
            max_frames=max_frames,
        )

    def stop_recording(self) -> dict:
        """Stop the current session recording."""
        return self.call("daemon.session.stopRecording")

    def recording_status(self) -> dict:
        """Get recording status."""
        return self.call("daemon.recordingStatus")

    # ── Credential Management ────────────────────────────────────────────

    def credential_store(self, target: str, username: str, password: str) -> dict:
        """Store a credential."""
        return self.call("credential.store", target=target, username=username, password=password)

    def credential_retrieve(self, target: str) -> dict:
        """Retrieve a credential."""
        return self.call("credential.retrieve", target=target)

    def credential_delete(self, target: str) -> dict:
        """Delete a credential."""
        return self.call("credential.delete", target=target)

    def credential_list(self) -> dict:
        """List all stored credential targets."""
        return self.call("credential.list")

    def credential_generate(self, length: int = 32) -> dict:
        """Generate a random password."""
        return self.call("credential.generate", length=length)

    # ── WebSocket Events ────────────────────────────────────────────────

    def events(self, wait_ms: float = 500) -> Any:
        """Yield legacy WebSocket batches, not native resumable observer events.

        Select http/ws for numeric loopback or https/wss for verified TLS.
        The legacy server has no wait negotiation; nondefault wait_ms is not
        supported. Compressed binary frames, loss and invalid batches fail
        explicitly instead of silently ending or claiming successful delivery.
        """
        if wait_ms != 500:
            raise WinInspectError("E_INVALID_ARGUMENT", "Legacy WebSocket wait negotiation unsupported")
        try:
            yield from legacy_events(self.transport, self.host, self.port, self.token,
                                     self.connect_timeout, self.ca_file, strict_loads)
        except LegacyEventError as exc:
            raise WinInspectError(exc.code, str(exc)) from None
