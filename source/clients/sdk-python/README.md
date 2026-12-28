# WinInspect Python SDK

Python client for the WinInspect desktop inspection and automation daemon.

## Current qualification status

The v0.5.0 WinInspect integration is a release-held candidate, not a published SDK
release. The package version remains 0.1.0 and the wire version remains 0.4.0.
An installed client is not proof of daemon admission, target identity or action
authority. Do not use the candidate on an uncontrolled desktop.

## Read-only REST observation

Use an explicitly configured daemon endpoint with the correct admission policy.
The candidate requires numeric loopback for plaintext HTTP; remote observation
requires verified HTTPS and a configured bearer token. TLS trust and daemon
configuration must be provisioned separately, not disabled to make a test pass.

```python
import os
from wininspect import Client

with Client(transport="http", host="127.0.0.1", port=8088,
            token=os.environ.get("WININSPECT_HTTP_TOKEN", "")) as client:
    print(client.health())
    print(client.list_windows())
```

Only explicit REST routes are supported. Capture is withheld on REST until the
server region contract and admission are qualified. Framed TCP legacy hello
works with an owned synthetic peer; the current client does not implement the
native authenticated mTLS/nonce contract. Do not treat plaintext TCP as a
secure remote administrative channel.

`connect_timeout` supplies one monotonic active-network I/O budget for each
HTTP/HTTPS exchange: connection attempts, TLS handshake, request write,
status/headers and body reads share the remaining time. Partial progress does
not restart the budget. The standard-library HTTP parser is retained, with
explicit rejection of malformed/duplicate `Content-Length`, duplicate or
unsupported `Transfer-Encoding`, conflicting length/encoding, and truncated
declared bodies. No ambient proxy, redirect or request replay is used. DNS
resolution, trust-store access, CPU work and OS scheduling are not hard-preempted;
this is not a hard wall-clock guarantee for the complete Python call.

## Legacy WebSocket events

Use the explicit `ws` (numeric loopback) or `wss` (verified TLS) transport on an
admitted endpoint. The SDK negotiates `wininspect.legacy-poll.v1` and requests a
text batch per poll. A stream is finite and may fail; reinspection is required
before starting a new observation. Legacy snapshot differences can miss
transient events and do not confer target or control authority.

The client enforces a 1 MiB frame and aggregate message limit before payload
buffering, a 64 KiB upgrade-response limit, and at most 64 incoming frames
(including control frames) and 32 polls per session. Each upgrade/poll uses an
absolute I/O deadline; fragments, ping/pong traffic and slow bytes cannot renew
it. The session budget is 15 seconds, checked when iteration resumes.

Close the event iterator on early exit. A paused iterator retains its socket;
there is no background timer that closes it while the caller is suspended.
For an already admitted `Client` instance:

```python
from contextlib import closing

with closing(client.events()) as events:
    print(next(events))  # Inspect one batch, then close the observation stream.
```

## Control, capture and recording

Existing convenience methods are retained for compatibility, but native capture,
verified target actions, recording, and authenticated control are release gates.
An RPC success envelope alone does not establish an action postcondition. If a
request has an unknown outcome, observe the target before considering a retry;
do not automatically replay it. The SDK does not currently qualify all of these
workflows against the held native daemon candidate.

## Errors and recovery

`WinInspectError` exposes `code`, `message` and optional `parameter`. Local
configuration and convenience-method errors name the field and accepted form
without echoing the supplied value. Invalid coordinates, booleans used as port
numbers, empty method names and inverted capture regions are rejected before
an RPC is sent. Generic `call()` remains a low-level interface: callers must
still follow the daemon's method schema and authority contract.

| Result | Meaning | Recovery |
|---|---|---|
| `E_INVALID_ARGUMENT` with `parameter` | Local validation rejected that argument before dispatch | Correct the named field; no automatic retry occurs |
| `E_UNSUPPORTED_TRANSPORT` | No qualified route for that method on the selected transport | Check the method/transport contract; do not bypass admission |
| Correlated daemon error | Daemon reported an error | Follow the code and inspect relevant state; this alone is not a rollback receipt |
| `E_OUTCOME_UNKNOWN` | No trustworthy completed response | Observe the target before considering another action; the TCP stream is retired |
| `E_EVENT_TIMEOUT` / `E_EVENT_RESOURCE_LIMIT` | Event I/O exhausted its time, byte or frame budget | Reinspect; no automatic reconnect or partial-success batch is returned |
| `E_EVENT_STREAM_LIMIT` / `E_EVENT_STREAM_LOST` | The finite observation ended or continuity was lost | Treat previous batches as partial observation; establish a fresh baseline explicitly |
| `ok: true` with a `result` | A structurally valid response was received | Interpret result fields and independently verify any target postcondition |

An empty window list is valid. A missing result, wrong request ID, malformed
error envelope or non-boolean `ok` is invalid. `result.sent == false` must stay
false even inside an `ok: true` envelope. Return dictionaries are retained;
convenience input methods do not turn that envelope into a success boolean.
