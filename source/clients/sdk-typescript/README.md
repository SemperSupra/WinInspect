# WinInspect TypeScript client

This client exposes framed TCP observations and requests. Its current transport
does **not** implement the daemon's authenticated nonce exchange or mTLS.
Use an explicitly admitted synthetic or legacy endpoint for qualification; do
not send credentials or assume that a successful TCP connection grants control.
Native authenticated interoperability remains a v0.5.0 release requirement.

## Read a target before requesting an action

```typescript
import { WinInspect } from 'wininspect';

const client = new WinInspect('127.0.0.1', 1985);
try {
  await client.connect();
  const identity = await client.daemonIdentity();
  const capabilities = await client.daemonCapabilities();
  const windows = await client.listWindows();
  // An empty array is a valid observation. listWindows returns HWND references.
  for (const window of windows) {
    const details = await client.getWindowInfo(window.hwnd);
    console.log(details.title, details.class_name, details.window_rect);
  }
} finally {
  await client.close();
}
```

Confirm the daemon identity, transport and action authority before mutation.
An HWND is a potentially stale observation, not a durable identity or permission.
Capability flags describe available features, not permission. Desktop coordinates
are signed 32-bit integers in physical pixels; negative values support displays
left of or above the primary display. Rectangles use `left`, `top`, `right`,
`bottom`, with exclusive right and bottom edges.

## Controller requests

`takeControl('agent' | 'script')` and `releaseControl('agent' | 'script')` return
`ControlReceipt { accepted: true, controller, postcondition: 'unverified' }` after
checking the daemon's inner receipt. These replace the former acknowledgement
booleans. `releaseControl` now requires the connection's controller role because
the native handler requires it. The old caller-supplied identity argument to
`takeControl` is rejected when nonempty; the daemon binds identity to the
cryptographically authenticated connection. A remote client cannot claim human
authority. This client currently lacks the authenticated transport needed for a
real control grant, so these paths remain fixture-only until that gate passes.
A control receipt is not a durable lease or proof that future input is allowed;
physical user input and daemon policy can invalidate control.

## Handle outcomes explicitly

`ensureVisible` and `ensureForeground` now return a `DesiredStateReceipt`:

```typescript
// Only in an authorized target/action fixture:
const receipt = await client.ensureVisible(targetHwnd, true);
// receipt.changed is the backend's change flag, not proof of convergence.
// receipt.postcondition is always 'unverified'. Obtain an independent fresh
// target observation before claiming success; do not convert this object to bool.
```

This is a deliberate correction to the earlier boolean API, which reported the
outer RPC acknowledgement as successful state convergence. Update callers that
used the old boolean result. Neither `changed: true` nor `changed: false` proves
the target's current state. A daemon refusal throws `WinInspectError` with its
code; a missing desired-state receipt throws `E_OUTCOME_UNKNOWN`.

| Error | Meaning and recovery |
|---|---|
| `E_INVALID_ARGUMENT` | The request was rejected by the client before dispatch. Correct the named field. |
| `E_NOT_DISPATCHED` | No RPC was dispatched by this attempt. Check request JSON, method, connection or pending-request capacity. |
| `E_OUTCOME_UNKNOWN` | The request may have executed. Observe independently before deciding whether to issue another request. |
| `E_INVALID_RESPONSE` | The observation does not match its contract. Check client/daemon versions and inspect the connection. |
| A daemon refusal code | The daemon rejected the request. Correct the stated policy, capability or target issue. |

The client does not automatically reconnect or replay an in-flight action.
`sent` or `highlighted` results report only the backend receipt, not a verified
desktop postcondition. Authenticated transport, complete cross-language numeric
and result-schema parity, native target-epoch parity, and full package
qualification are still required.

## Wire validation

The decoder rejects invalid UTF-8, a leading byte-order mark, duplicate decoded
member names, unpaired Unicode surrogates, non-finite numbers and nonzero numbers
that underflow to zero. JSON is limited to 10 MiB and 256 nested containers.
A successful response must contain `result`, including valid `null`, `false`,
empty text or empty collections. A reported failure must contain a nonempty
string error code and a string message. Malformed replies retire the connection
and leave all pending requests `E_OUTCOME_UNKNOWN`; error text excludes received
payload fragments. The client does not automatically reconnect or replay them.

Before writing a request, the transport rejects invalid method names, non-finite
numeric scalars and invalid Unicode scalar strings/member names, then checks the
emitted JSON against the same byte/depth limits. These local failures return
`E_NOT_DISPATCHED` and leave an admitted connection usable. Ordinary omitted
optional-`undefined` fields and custom-object/`toJSON` behavior retain
`JSON.stringify` semantics; this is not a guarantee that arbitrary JavaScript
values serialize unchanged. Numbers retain JavaScript binary64 precision,
including rounding outside the safe-integer range. Validate field-specific
identity and numeric requirements separately.
