/** One explicit tool invocation, at most one daemon dispatch. */
import { DaemonClient, WinInspectTransportError } from './daemon-client.js';
import { prepareToolArguments, methodToolResult, toolResult, unknownToolOutcome,
  type ToolDefinition, type ToolResult } from './tools.js';

export class ToolExecutor {
  private connected = false;
  private connecting: Promise<void> | undefined;

  constructor(private readonly daemon: DaemonClient) {}

  private async ensureConnection(): Promise<void> {
    if (this.connected) return;
    if (!this.connecting) {
      this.connecting = this.daemon.connect().then(() => { this.connected = true; });
    }
    try { await this.connecting; }
    finally { this.connecting = undefined; }
  }

  async execute(tool: ToolDefinition, args: unknown): Promise<ToolResult> {
    const prepared = prepareToolArguments(tool, args);
    if (!prepared.ok) return prepared.result;
    // Discovery never needs a connection. Validation precedes all network work.
    // A later, explicit call may establish a new connection; this call is never replayed.
    try { await this.ensureConnection(); }
    catch {
      return toolResult({ ok: false, error: { code: 'E_NOT_DISPATCHED',
        message: 'Daemon unavailable or handshake incompatible. Check the endpoint, daemon and supported transport before making a new request' } });
    }
    try {
      const response = await this.daemon.send(tool.daemonMethod, prepared.params);
      if (response.error?.code === 'E_OUTCOME_UNKNOWN') this.close();
      return methodToolResult(tool, response);
    } catch (error) {
      this.close();
      if (error instanceof WinInspectTransportError && error.code === 'E_NOT_DISPATCHED')
        return toolResult({ ok: false, error: { code: 'E_NOT_DISPATCHED',
          message: 'Request was not dispatched. Check connection and capacity before making a new request' } });
      return unknownToolOutcome();
    }
  }

  close(): void {
    this.connected = false;
    this.daemon.close();
  }
}
