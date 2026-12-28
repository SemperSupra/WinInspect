/**
 * WinInspect v0.5 native TCP transport.
 *
 * Same framing as the native daemon: 4-byte big-endian byte length, JSON
 * payload, uncompressed unless compression was explicitly negotiated.
 * This client never negotiates compression or authenticated key exchange.
 * No automatic reconnect/replay of potentially mutating requests.
 */
import * as net from 'node:net';
import { randomUUID } from 'node:crypto';
import { strictWireJson, wireJsonReplacer } from './wire-json.js';

const WIRE_VERSION = '0.4.0';
const MAX_FRAME_BYTES = 10 * 1024 * 1024;
const COMPRESSED_BIT = 0x80000000;

export interface DaemonResponse {
  ok: boolean;
  result?: unknown;
  error?: { code?: string; message?: string; data?: unknown };
  error_message?: string;
}

export class WinInspectTransportError extends Error {
  constructor(public readonly code: 'E_NOT_DISPATCHED' | 'E_OUTCOME_UNKNOWN', message: string) {
    super(message);
    this.name = 'WinInspectTransportError';
  }
}

type Inflight = {
  resolve: (response: DaemonResponse) => void;
  reject: (error: Error) => void;
  timeout: ReturnType<typeof setTimeout>;
};

export class DaemonClient {
  private socket: net.Socket | null = null;
  private buffer = Buffer.alloc(0);
  private ready = false;
  private connecting: {
    resolve: () => void;
    reject: (err: Error) => void;
    timer: ReturnType<typeof setTimeout>;
  } | null = null;
  private pending = new Map<string, Inflight>();

  constructor(
    private host: string,
    private port: number,
    private requestTimeoutMs = 10000
  ) {}

  async connect(timeoutMs = 5000): Promise<void> {
    if (this.socket) throw new Error('Connection already opened');
    this.ready = false;
    this.buffer = Buffer.alloc(0);
    return new Promise((resolve, reject) => {
      const timer = setTimeout(
        () => this.fail(new Error('WinInspect framed hello timeout')), timeoutMs
      );
      this.connecting = { resolve, reject, timer };
      try {
        const sock = net.createConnection({ host: this.host, port: this.port });
        this.socket = sock;
        sock.on('data', (chunk: Buffer) => {
          if (this.socket !== sock) return; // stale connection generation
          try {
            this.consume(chunk);
          } catch (error) {
            this.fail(error instanceof Error ? error : new Error('Invalid WinInspect frame'));
          }
        });
        sock.on('error', (error: Error) => {
          if (this.socket === sock) this.fail(error);
        });
        sock.on('close', () => {
          if (this.socket === sock) this.fail(new Error('WinInspect connection closed'));
        });
      } catch (error) {
        this.fail(error instanceof Error ? error : new Error('Cannot open WinInspect transport'));
      }
    });
  }

  private fail(error: Error): void {
    this.ready = false;
    const sock = this.socket;
    this.socket = null;
    this.buffer = Buffer.alloc(0);
    if (this.connecting) {
      clearTimeout(this.connecting.timer);
      this.connecting.reject(error);
      this.connecting = null;
    }
    for (const pending of this.pending.values()) {
      clearTimeout(pending.timeout);
      pending.reject(new WinInspectTransportError('E_OUTCOME_UNKNOWN',
        'Request outcome unknown; verify before retrying: ' + error.message));
    }
    this.pending.clear();
    sock?.destroy();
  }

  private consume(chunk: Buffer): void {
    // Bound the accumulated read allocation, including header and a limited
    // number of coalesced frames. Native max for any individual payload is 10MiB.
    if (this.buffer.length + chunk.length > 2 * MAX_FRAME_BYTES + 8)
      throw new Error('WinInspect receive buffer exceeds limit');
    this.buffer = Buffer.concat([this.buffer, chunk]);
    while (this.buffer.length >= 4) {
      const rawLength = this.buffer.readUInt32BE(0);
      if (rawLength & COMPRESSED_BIT)
        throw new Error('Unnegotiated compressed WinInspect frame');
      if (rawLength === 0 || rawLength > MAX_FRAME_BYTES)
        throw new Error('Invalid WinInspect frame length');
      if (this.buffer.length < rawLength + 4) return;
      const payload = this.buffer.subarray(4, rawLength + 4);
      this.buffer = this.buffer.subarray(rawLength + 4);
      const message = strictWireJson(payload);
      if (typeof message !== 'object' || !message || Array.isArray(message))
        throw new Error('WinInspect frame JSON root must be an object');
      this.onFrame(message as Record<string, unknown>);
    }
  }

  private onFrame(message: Record<string, unknown>): void {
    if (!this.ready) {
      if (message.type !== 'hello' || message.version !== WIRE_VERSION ||
          'nonce' in message || 'signature' in message)
        throw new Error('WinInspect hello version or authentication unsupported');
      if (!this.connecting) throw new Error('Unsolicited WinInspect hello');
      this.ready = true;
      clearTimeout(this.connecting.timer);
      this.connecting.resolve();
      this.connecting = null;
      return;
    }

    const id = message.id;
    if (typeof id !== 'string' || !this.pending.has(id))
      throw new Error('Unexpected or duplicate WinInspect response ID');
    const error = message.error;
    const detail = error && typeof error === 'object' && !Array.isArray(error)
      ? error as Record<string, unknown> : {};
    if (typeof message.ok !== 'boolean' ||
        (message.ok && !Object.hasOwn(message, 'result')) ||
        (!message.ok && (typeof detail.code !== 'string' || detail.code.length === 0 ||
                        typeof detail.message !== 'string'))) {
      // Retain ownership until validation completes: fail() retires this stream
      // and rejects *all* pending calls as uncertain, without replay.
      throw new Error('WinInspect response contract violated');
    }
    const entry = this.pending.get(id)!;
    this.pending.delete(id);
    clearTimeout(entry.timeout);
    entry.resolve({
      ok: message.ok,
      result: message.result,
      error: { code: typeof detail.code === 'string' ? detail.code : undefined,
               message: typeof detail.message === 'string' ? detail.message : undefined,
               ...(Object.hasOwn(detail, 'data') ? { data: detail.data } : {}) },
      error_message: typeof detail.message === 'string' ? detail.message : undefined,
    });
  }

  async send(method: string, params: Record<string, unknown> = {}): Promise<DaemonResponse> {
    if (typeof method !== 'string' || method.length === 0 ||
        /[\s\p{White_Space}\u0000-\u001f\u007f]/u.test(method))
      throw new WinInspectTransportError('E_NOT_DISPATCHED',
        'RPC method must be a nonempty string without whitespace or control characters');
    if (!this.socket || !this.ready)
      throw new WinInspectTransportError('E_NOT_DISPATCHED', 'Not connected');
    if (this.pending.size >= 16)
      throw new WinInspectTransportError('E_NOT_DISPATCHED', 'WinInspect pending RPC limit reached');
    const id = 'wi-' + randomUUID();
    let payload: Buffer;
    try {
      payload = Buffer.from(JSON.stringify({
        id, method, params: { ...params, protocol_version: WIRE_VERSION },
      }, wireJsonReplacer), 'utf8');
      // Serialization can otherwise preserve invalid surrogate escapes or
      // excessive depth. Local failure has no stream effects and sends no bytes.
      strictWireJson(payload);
    } catch {
      throw new WinInspectTransportError('E_NOT_DISPATCHED', 'Request is not valid bounded JSON');
    }
    if (!payload.length || payload.length > MAX_FRAME_BYTES)
      throw new WinInspectTransportError('E_NOT_DISPATCHED', 'WinInspect request exceeds frame limit');
    const frame = Buffer.allocUnsafe(4 + payload.length);
    frame.writeUInt32BE(payload.length, 0);
    payload.copy(frame, 4);

    return new Promise((resolve, reject) => {
      const timeout = setTimeout(() => {
        // Timeout does NOT prove that an action was not dispatched.
        this.pending.delete(id);
        const message = 'WinInspect response timeout; outcome unknown; do not automatically retry';
        resolve({ ok: false, error: { code: 'E_OUTCOME_UNKNOWN', message },
          error_message: message });
        // A late response would have no corresponding request ID.
        // Close this session rather than mistakenly pairing it with a new call.
        this.fail(new Error('WinInspect session invalid after response timeout'));
      }, this.requestTimeoutMs);
      this.pending.set(id, { resolve, reject, timeout });
      try {
        this.socket!.write(frame);
      } catch (error) {
        this.fail(error instanceof Error ? error : new Error('WinInspect TCP write failed'));
      }
    });
  }

  close(): void {
    this.fail(new Error('WinInspect client closed'));
  }
}
