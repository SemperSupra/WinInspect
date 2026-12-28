# WinInspect MCP relay

The relay exposes a discoverable client tool catalogue over stdio. A catalogue
entry describes a request this client knows how to form; it is not a promise that
the connected daemon supports it or that the caller has permission to execute it.

Start the built relay with `node dist/index.js`. `WININSPECT_HOST` defaults to
`127.0.0.1`; `WININSPECT_PORT` defaults to `1985` and must be an integer from 1 to
65535. The current framed TCP transport does not implement authenticated nonce
exchange or mTLS. Use an explicitly admitted synthetic or legacy endpoint for
qualification. Authenticated native interoperability remains a release gate.

After installing a locally built package, the executable is `wininspect-mcp`.
Use `wininspect-mcp --help` for usage or `--version` for the package version;
both exit without connecting, even when daemon configuration is invalid. An
MCP host starts the executable with no arguments. Unknown arguments and invalid
configuration exit with status 2 and a diagnostic on stderr.

## Discover, observe, then request

`tools/list` is available without connecting to the daemon. On an explicit
`tools/call`, the relay validates the arguments, attempts one bounded connection
if necessary, then dispatches at most one daemon request. Concurrent first calls
share the initial connection attempt. A failed request is never replayed.

Begin with `daemon_identity`, `daemon_health`, and `daemon_capabilities` when the
transport is admitted. Compare the identity to the intended target. Use
`list_windows` and `get_window_info` to inspect candidate targets; an HWND can
become stale or be reused and does not itself grant action authority.

Every advertised tool supplies a human-readable title and explicit read-only and
mutation hints. MCP annotations are advisory. The host remains responsible for
review/consent, and the daemon enforces policy. This relay does not implement a
confirmation dialog or confer a control lease through an annotation.

Arguments use the advertised JSON Schema. Screen coordinates are signed 32-bit
integers in physical desktop pixels; negative coordinates are valid. Invalid
requests identify a known field and expected type or range without echoing
provided values, unknown field names, tokens or text to logs.

## Results and recovery

| Result | Interpretation |
|---|---|
| Empty list `[]` | A valid empty observation. |
| `E_INVALID_ARGUMENT` | Nothing dispatched; correct the named field using the tool schema. |
| `E_NOT_DISPATCHED` | Nothing dispatched by this attempt; check request JSON/method, endpoint, daemon, transport or capacity before a new request. |
| `E_INVALID_RESPONSE` | The daemon observation has the wrong result shape. Check versions and connection; it is not an empty observation. |
| `E_OUTCOME_UNKNOWN` | A request may have executed. Obtain independent state before deciding whether another request is appropriate. |
| `E_BACKEND_ACTION_UNCONFIRMED` | The backend did not confirm the operation. Observe before retrying. |
| Other daemon error | Preserve its code and resolve the stated refusal. |

Desired-state tools return `{ "changed": true/false, "postcondition": "unverified" }`.
Neither value proves convergence. Input `sent` and highlight receipts are also
backend reports, not independent postcondition evidence. Do not infer permission
from capabilities, replay uncertain input, or use a coordinate as a durable
target identity.

The relay writes MCP protocol traffic to stdout and bounded operational
diagnostics to stderr. It does not log raw arguments. Diagnostic error strings
from a transport are not dumped to stderr because they may contain received data.

The wire transport also rejects ambiguous or malformed JSON and invalid response
envelopes before producing a tool result. Invalid post-dispatch replies retire
the connection and mark pending calls uncertain, without automatic replay.
Outgoing scalar/method validation and a check of the serialized JSON run before
socket writes; local rejection leaves the admitted connection usable. See the
[SDK wire contract](../sdk-typescript/README.md#wire-validation) for exact
byte/depth, Unicode and numeric rules. Ordinary JavaScript binary64 rounding and
custom-object/`toJSON` semantics remain; do not infer complete numeric or nested
result-schema parity from these checks.
