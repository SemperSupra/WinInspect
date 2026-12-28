"""Bounded legacy WebSocket observation, not a native observer cursor contract.

The native legacy endpoint emits at most 1 MiB per batch in a finite session.
The provider's public WebSocket subclass seam lets us enforce that limit before
payload buffering while retaining its handshake, masking, control responses,
fragment assembly and UTF-8 validation. Network deadlines do not bound OS DNS
resolution, scheduling or synchronous caller/decoder work.
"""
import ipaddress
import re
import socket
import ssl
import struct
import threading
import time

MAX_EVENT_BYTES = 1024 * 1024
MAX_UPGRADE_BYTES = 64 * 1024
MAX_EVENT_FRAMES = 64
MAX_EVENT_POLLS = 32
MAX_EVENT_SESSION_SECONDS = 15.0


class LegacyEventError(Exception):
    def __init__(self, code, message):
        self.code = code
        super().__init__(message)


def _remaining(deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise LegacyEventError('E_EVENT_TIMEOUT', 'Event I/O deadline exceeded; reinspection required')
    return remaining


def _connect(host, port, deadline):
    # OS resolution is synchronous and cannot be preempted by a socket timeout.
    # After it returns, every address attempt consumes the same remaining budget.
    addresses = socket.getaddrinfo(host, port, 0, socket.SOCK_STREAM)
    last_error = None
    for family, socktype, protocol, _name, address in addresses:
        _remaining(deadline)
        candidate = socket.socket(family, socktype, protocol)
        try:
            candidate.settimeout(_remaining(deadline))
            candidate.connect(address)
            _remaining(deadline)
            return candidate
        except OSError as exc:
            last_error = exc
            candidate.close()
        except BaseException:
            candidate.close()
            raise
    if last_error is not None:
        raise last_error
    raise OSError('No event endpoint address')


class _DeadlineSocket:
    """Apply the remaining absolute budget to every provider socket operation.

    The provider reads upgrade headers byte by byte and can read multiple data
    or control frames before returning. An inactivity timeout alone therefore
    cannot bound either phase. This adapter owns no thread or background task.
    """
    def __init__(self, raw, deadline, byte_limit=None):
        self._raw = raw
        self.begin(deadline, byte_limit)

    def begin(self, deadline, byte_limit=None):
        self.deadline = deadline
        self.byte_limit = byte_limit

    def gettimeout(self):
        return _remaining(self.deadline)

    def settimeout(self, _timeout):
        # Provider inactivity settings cannot extend the owning phase budget.
        self._raw.settimeout(_remaining(self.deadline))

    def recv(self, size, *args):
        self._raw.settimeout(_remaining(self.deadline))
        if self.byte_limit is not None:
            size = min(size, self.byte_limit + 1)
        result = self._raw.recv(size, *args)
        _remaining(self.deadline)
        if self.byte_limit is not None:
            self.byte_limit -= len(result)
            if self.byte_limit < 0:
                raise LegacyEventError('E_EVENT_RESOURCE_LIMIT', 'WebSocket upgrade exceeds byte limit')
        return result

    def send(self, data, *args):
        self._raw.settimeout(_remaining(self.deadline))
        sent = self._raw.send(data, *args)
        _remaining(self.deadline)
        return sent

    def __getattr__(self, name):
        return getattr(self._raw, name)


def _bounded_websocket(websocket):
    class BoundedWebSocket(websocket.WebSocket):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, **kwargs)
            self.received_frames = 0
            self.message_bytes = 0

        def begin_poll(self):
            self.message_bytes = 0

        def _read_exact(self, count):
            result = bytearray()
            while len(result) < count:
                if self.sock is None:
                    raise LegacyEventError('E_EVENT_STREAM_LOST', 'Event socket closed')
                chunk = self.sock.recv(min(65536, count - len(result)))
                if not chunk:
                    raise LegacyEventError('E_EVENT_STREAM_LOST', 'Event frame truncated; reinspection required')
                result.extend(chunk)
            return bytes(result)

        def recv_frame(self):
            # recv_data() otherwise allocates/reassembles an advertised payload
            # before it reaches the caller's decoder. Read only the fixed-size
            # RFC 6455 header first; hand the bounded ABNF frame back to the
            # existing provider for control and fragmented-message semantics.
            self.received_frames += 1
            if self.received_frames > MAX_EVENT_FRAMES:
                raise LegacyEventError('E_EVENT_RESOURCE_LIMIT', 'Event session frame limit exceeded')
            first, second = self._read_exact(2)
            fin, opcode, size = first >> 7, first & 15, second & 127
            if (first & 0x70 or second & 0x80 or opcode not in websocket.ABNF.OPCODES
                    or (opcode >= 8 and (not fin or size >= 126))):
                raise LegacyEventError('E_EVENT_STREAM_LOST', 'Invalid server event frame')
            if size == 126:
                size = struct.unpack('!H', self._read_exact(2))[0]
                if size < 126:
                    raise LegacyEventError('E_EVENT_STREAM_LOST', 'Nonminimal event frame length')
            elif size == 127:
                size = struct.unpack('!Q', self._read_exact(8))[0]
                if size < 65536 or size >= 1 << 63:
                    raise LegacyEventError('E_EVENT_STREAM_LOST', 'Invalid extended event frame length')
            if opcode == websocket.ABNF.OPCODE_BINARY:
                raise LegacyEventError('E_UNSUPPORTED_EVENT_ENCODING', 'Legacy binary event encoding unsupported')
            if size > MAX_EVENT_BYTES:
                raise LegacyEventError('E_EVENT_RESOURCE_LIMIT', 'Event frame exceeds byte limit')
            if opcode in (websocket.ABNF.OPCODE_TEXT, websocket.ABNF.OPCODE_CONT):
                self.message_bytes += size
                if self.message_bytes > MAX_EVENT_BYTES:
                    raise LegacyEventError('E_EVENT_RESOURCE_LIMIT', 'Event message exceeds byte limit')
            frame = websocket.ABNF(fin, 0, 0, 0, opcode, 0, self._read_exact(size))
            frame.validate()
            return frame

    return BoundedWebSocket


def legacy_events(transport, host, port, token, timeout, ca_file, decode):
    """Yield bounded legacy text batches; close the iterator on an early exit.

    Session expiry is checked on iteration; a paused caller retains ownership
    of the socket. No background timer is created to close a suspended iterator.
    """
    scheme = {'http': 'ws', 'ws': 'ws', 'https': 'wss', 'wss': 'wss'}.get(transport)
    if scheme is None:
        raise LegacyEventError('E_UNSUPPORTED_TRANSPORT', 'Use an explicit HTTP or WebSocket endpoint')
    if not isinstance(host, str) or not host:
        raise LegacyEventError('E_INVALID_ARGUMENT', 'Invalid event endpoint host')
    try:
        ip = ipaddress.ip_address(host)
    except ValueError:
        ip = None
    if ip is None and (not isinstance(host, str) or not re.fullmatch(r'[A-Za-z0-9.-]+', host)):
        raise LegacyEventError('E_INVALID_ARGUMENT', 'Invalid event endpoint host')
    if type(port) is not int or not 1 <= port <= 65535:
        raise LegacyEventError('E_INVALID_ARGUMENT', 'Invalid event endpoint port')
    if not isinstance(token, str) or any(not 33 <= ord(c) <= 126 for c in token):
        raise LegacyEventError('E_INVALID_ARGUMENT', 'Invalid bearer token')
    if type(timeout) not in (int, float) or not 0 < timeout <= threading.TIMEOUT_MAX:
        raise LegacyEventError('E_INVALID_ARGUMENT', 'Invalid event timeout')
    if scheme == 'ws' and (ip is None or not ip.is_loopback):
        raise LegacyEventError('E_NOT_DISPATCHED', 'Use verified WSS outside numeric loopback')
    try:
        import websocket
    except ImportError:
        raise LegacyEventError('E_UNSUPPORTED_TRANSPORT', 'WebSocket dependency unavailable') from None
    authority = '[' + host + ']' if ip is not None and ip.version == 6 else host
    url = f'{scheme}://{authority}:{port}/api/v1/events'
    raw = None
    ws = None
    try:
        # Preconnect directly: no ambient proxy, no automatic redirect and no
        # bearer transmission until an explicitly verified TLS connection.
        admission_deadline = time.monotonic() + timeout
        raw = _connect(host, port, admission_deadline)
        if scheme == 'wss':
            context = ssl.create_default_context(cafile=ca_file)
            raw.settimeout(_remaining(admission_deadline))
            raw = context.wrap_socket(raw, server_hostname=host)
        bounded = _DeadlineSocket(raw, admission_deadline, MAX_UPGRADE_BYTES)
        headers = {'Authorization': 'Bearer ' + token} if token else {}
        ws = websocket.create_connection(url, timeout=_remaining(admission_deadline), socket=bounded,
                                         class_=_bounded_websocket(websocket),
                                         redirect_limit=0, header=headers, suppress_origin=True,
                                         subprotocols=['wininspect.legacy-poll.v1'])
        if ws.getstatus() != 101 or ws.getsubprotocol() != 'wininspect.legacy-poll.v1':
            raise LegacyEventError('E_EVENT_ADMISSION', 'WebSocket upgrade or poll protocol rejected')
        session_deadline = time.monotonic() + MAX_EVENT_SESSION_SECONDS
        previous = 0
        while previous < MAX_EVENT_POLLS:
            if time.monotonic() >= session_deadline:
                raise LegacyEventError('E_EVENT_STREAM_LIMIT', 'Finite legacy session expired; reinspection required')
            bounded.begin(min(session_deadline, time.monotonic() + timeout))
            ws.begin_poll()
            ws.send('poll')
            opcode, payload = ws.recv_data()
            _remaining(bounded.deadline)
            if opcode == websocket.ABNF.OPCODE_CLOSE:
                raise LegacyEventError('E_EVENT_STREAM_LOST', 'Event stream closed; reinspection required')
            if opcode != websocket.ABNF.OPCODE_TEXT:
                raise LegacyEventError('E_UNSUPPORTED_EVENT_ENCODING', 'Legacy binary event encoding unsupported')
            frame = decode(payload)
            _remaining(bounded.deadline)
            if (not isinstance(frame, dict) or type(frame.get('t')) is not int
                    or frame['t'] != previous + 1 or frame['t'] > 9007199254740991
                    or not isinstance(frame.get('e'), list)):
                raise LegacyEventError('E_EVENT_STREAM_LOST', 'Incomplete or discontinuous event batch; reinspection required')
            previous = frame['t']
            yield frame
        raise LegacyEventError('E_EVENT_STREAM_LIMIT', 'Finite legacy session exhausted; reinspection required')
    except LegacyEventError:
        raise
    except websocket.WebSocketBadStatusException:
        raise LegacyEventError('E_EVENT_ADMISSION', 'WebSocket admission refused') from None
    except (TimeoutError, websocket.WebSocketTimeoutException):
        raise LegacyEventError('E_EVENT_TIMEOUT', 'Event I/O deadline exceeded; reinspection required') from None
    except (OSError, ValueError, websocket.WebSocketException):
        raise LegacyEventError('E_EVENT_STREAM_LOST', 'Event transport or decoding failed; reinspection required') from None
    finally:
        if ws is not None:
            ws.shutdown()
        if raw is not None:
            raw.close()
