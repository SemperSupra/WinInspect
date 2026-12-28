"""One direct HTTP exchange with a shared monotonic network-I/O deadline.

Use the stdlib HTTP parser; add deadline checks at its underlying socket reads,
not between high-level reads that may themselves loop indefinitely on trickles.
No proxy, redirect, reconnect/replay, background thread or global socket setting.
System name resolution cannot be interrupted safely here: its elapsed time is
charged to the budget and checked before a connection is attempted, but a stuck
resolver or OS scheduler is not covered by a hard wall-clock guarantee.
"""
import http.client
import io
import ipaddress
import socket
import time


def _remaining(deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError('HTTP I/O deadline exceeded')
    return remaining


class _DeadlineReader(io.RawIOBase):
    def __init__(self, raw, sock, deadline):
        super().__init__()
        self._raw = raw
        self._sock = sock
        self._deadline = deadline

    def readable(self):
        return True

    def readinto(self, target):
        if self.closed:
            raise ValueError('I/O operation on closed HTTP reader')
        self._sock.settimeout(_remaining(self._deadline))
        count = self._raw.readinto(target)
        _remaining(self._deadline)
        return count

    def close(self):
        if not self.closed:
            try:
                self._raw.close()
            finally:
                super().close()


class _DeadlineSocket:
    def __init__(self, sock, deadline):
        self._sock = sock
        self._deadline = deadline

    def sendall(self, data):
        self._sock.settimeout(_remaining(self._deadline))
        self._sock.sendall(data)
        _remaining(self._deadline)

    def makefile(self, mode):
        if mode != 'rb':
            raise ValueError('HTTP reader requires binary read mode')
        # Keep socket.makefile's ownership reference: HTTPConnection may close
        # its socket as soon as it sees Connection: close, before body reading.
        raw = self._sock.makefile('rb', buffering=0)
        return io.BufferedReader(_DeadlineReader(raw, self._sock, self._deadline))

    def close(self):
        self._sock.close()


def _connect(host, port, deadline, context):
    _remaining(deadline)
    try:
        ipaddress.ip_address(host)
        flags = socket.AI_NUMERICHOST
    except ValueError:
        flags = 0
    addresses = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM, flags=flags)
    _remaining(deadline)  # DNS may have spent the whole budget; dispatch nothing.
    last_error = OSError('No address for HTTP endpoint')
    raw = None
    for family, socktype, proto, _, address in addresses:
        _remaining(deadline)
        candidate = socket.socket(family, socktype, proto)
        try:
            candidate.settimeout(_remaining(deadline))
            candidate.connect(address)
            _remaining(deadline)
            raw = candidate
            break
        except BaseException as exc:
            candidate.close()
            if not isinstance(exc, OSError):
                raise
            last_error = exc
    if raw is None:
        raise last_error
    try:
        if context is not None:
            # The caller supplies a normal verifying default context. Preserve
            # hostname/SNI verification; never transmit bearer or HTTP first.
            raw = context.wrap_socket(raw, server_hostname=host,
                                      do_handshake_on_connect=False)
            raw.settimeout(_remaining(deadline))
            raw.do_handshake()
            _remaining(deadline)
        return _DeadlineSocket(raw, deadline)
    except BaseException:
        raw.close()
        raise


class _Connection(http.client.HTTPConnection):
    def __init__(self, host, port, deadline, context):
        super().__init__(host, port, timeout=_remaining(deadline))
        self._deadline = deadline
        self._context = context

    def connect(self):
        self.sock = _connect(self.host, self.port, self._deadline, self._context)


def _body_length(response, limit):
    # http.client intentionally treats invalid/negative Content-Length as
    # unknown length and uses the first duplicate. Do not let that permissive
    # fallback turn ambiguous framing into an accepted daemon response.
    lengths = response.headers.get_all('Content-Length', [])
    transfers = response.headers.get_all('Transfer-Encoding', [])
    if len(lengths) > 1 or len(transfers) > 1 or (lengths and transfers):
        raise ValueError('Ambiguous HTTP response framing')
    if transfers and transfers[0].strip(' \t').lower() != 'chunked':
        raise ValueError('Unsupported HTTP transfer encoding')
    if not lengths:
        return None  # Existing chunked or close-delimited responses remain valid.
    length = lengths[0].strip(' \t')
    if not length or any(c < '0' or c > '9' for c in length):
        raise ValueError('Invalid HTTP content length')
    significant = length.lstrip('0') or '0'
    if len(significant) > len(str(limit)):
        raise ValueError('HTTP response exceeds limit')
    declared = int(significant)
    if declared > limit:
        raise ValueError('HTTP response exceeds limit')
    return declared


def request_bytes(host, port, method, path, body, headers, timeout, limit, context=None):
    """Return status/body for one request; consume no non-2xx response body.

    The absolute budget covers address lookup accounting, connection attempts,
    TLS handshake, request writes, status/header reads, and body framing/reads.
    It bounds network waits, not synchronous DNS, trust-store I/O or JSON CPU.
    Only pre-request address connection failures may select the next resolved
    address. The HTTP request is emitted once; it is never replayed.
    """
    deadline = time.monotonic() + timeout
    connection = _Connection(host, port, deadline, context)
    try:
        connection.request(method, path, body=body, headers=headers)
        with connection.getresponse() as response:
            _remaining(deadline)
            if not 200 <= response.status < 300:
                return response.status, b''
            declared = _body_length(response, limit)
            data = response.read(limit + 1)
            _remaining(deadline)
            if len(data) > limit:
                raise ValueError('HTTP response exceeds limit')
            # read(amt) intentionally does not raise IncompleteRead for a
            # short Content-Length body in http.client. Enforce it explicitly.
            if declared is not None and len(data) != declared:
                raise ValueError('Incomplete HTTP response body')
            return response.status, data
    finally:
        connection.close()
