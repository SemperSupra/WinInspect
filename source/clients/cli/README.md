# Native WinInspect CLI interaction contract

`wininspect --help`, `-h`, `/?`, or `help` prints command help to stdout and exits
successfully without connecting to the daemon. Missing or invalid command usage
exits with status 2. Protocol JSON remains the default result format.

`--plain` prints linear labelled results for narrow terminals and narration.
Empty lists say `No items`; rows identify their position. Received strings and
property names retain JSON escaping, so control characters cannot issue terminal
commands or move the cursor. This format is intended for people; scripts should
continue to consume `--json`. Native screen-reader acceptance is still required.

## Lifecycle outcomes

`daemon status` returns the daemon's status response. An unreachable endpoint is
reported as a failed observation and never presented as proof that the daemon
has stopped.

`daemon start` only launches the adjacent executable for the default local named
pipe and only after the endpoint open reports `ERROR_FILE_NOT_FOUND`. An existing
endpoint is queried for status. A remote TCP or custom pipe endpoint must use its
approved operator lifecycle; launching a local executable cannot start that
selected target. The module path is checked for failure/truncation before launch.

Successful `CreateProcessW` means Windows accepted the launch. It does not prove
daemon readiness. The client returns `E_READINESS_UNVERIFIED` on stderr with exit
status 1; query `daemon status` before deciding whether another lifecycle action
is appropriate. Do not automatically repeat a launch after that receipt.

`daemon stop` and `daemon restart` send one version-bound `daemon.shutdown`
request and examine its correlated response. A daemon refusal is preserved.
Failure after dispatch is `E_OUTCOME_UNKNOWN`. Even a valid acknowledgement is
`E_POSTCONDITION_UNVERIFIED`: it does not establish process exit. `restart` does
not launch a replacement after any of these unverified states.

The current core registers `daemon.shutdown`, but its daemon-owned shutdown
callback is intentionally not installed and returns `E_SHUTDOWN_UNAVAILABLE`.
There is also no qualified process-exit/readiness oracle. Lifecycle completion remains a release blocker;
these changes correct misleading reports and unsafe follow-on launch behavior,
not a permanent reduction in the intended start/stop/restart functionality.
The new acknowledgement read uses one five-second I/O deadline and a 64 KiB
uncompressed receipt cap. Existing connection/authentication and synchronous
named-pipe send behavior still require native liveness qualification; this is
not a whole-command hard-time-bound guarantee.

All lifecycle failures and unverified outcomes exit 1. An ordinary successful
RPC is an acknowledgement or observation, not independent proof of a desktop
postcondition. Unknown outcomes require observation before retrying.
