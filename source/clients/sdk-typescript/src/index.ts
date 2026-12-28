/**
 * WinInspect TypeScript SDK — programmatic desktop inspection and control.
 *
 * Usage:
 *   const wi = new WinInspect();
 *   await wi.connect();
 *   const info = await wi.daemonIdentity();
 *   const windows = await wi.listWindows();
 *   await wi.close();
 */
import { DaemonClient, type DaemonResponse } from './client.js';
export { WinInspectTransportError } from './client.js';

export class WinInspectError extends Error {
  // Optional daemon evidence; retaining it does not make a failed call successful.
  constructor(public readonly code: string, message: string, public readonly data?: unknown) {
    super(message);
    this.name = 'WinInspectError';
  }
}
function checkedResult(response: DaemonResponse): unknown {
  if (response.ok !== true)
    throw new WinInspectError(response.error?.code ?? 'E_DAEMON_REJECTED',
      response.error?.message ?? response.error_message ?? 'Daemon rejected request',
      response.error?.data);
  return response.result;
}
function resultObject<T>(response: DaemonResponse): T {
  const result = checkedResult(response);
  if (typeof result !== 'object' || result === null || Array.isArray(result))
    throw new WinInspectError('E_INVALID_RESPONSE', 'Expected daemon result object');
  return result as T;
}
function resultArray<T>(response: DaemonResponse): T[] {
  const result = checkedResult(response);
  if (!Array.isArray(result))
    throw new WinInspectError('E_INVALID_RESPONSE', 'Expected daemon result array');
  return result as T[];
}
function resultString(response: DaemonResponse, key: string): string {
  const value = resultObject<Record<string, unknown>>(response)[key];
  if (typeof value !== 'string')
    throw new WinInspectError('E_INVALID_RESPONSE', 'Missing string result: ' + key);
  return value;
}

function resultFlag(response: DaemonResponse, key: string): boolean {
  const value = resultObject<Record<string, unknown>>(response)[key];
  if (typeof value !== 'boolean')
    throw new WinInspectError('E_INVALID_RESPONSE', 'Missing boolean result: ' + key);
  return value;
}
function mouseButton(button: string): number {
  switch (button) {
    case 'left': return 0;
    case 'right': return 1;
    case 'middle': return 2;
    default: throw new WinInspectError('E_INVALID_ARGUMENT', 'Expected left, right or middle button');
  }
}

/** Physical desktop rectangle. Right and bottom are exclusive. */
export interface DesktopRect {
  left: number;
  top: number;
  right: number;
  bottom: number;
}

/** listWindows/listChildren return handles; getWindowInfo provides the optional details. */
export interface WindowInfo {
  hwnd: string;
  title?: string;
  class_name?: string;
  parent?: string;
  owner?: string;
  window_rect?: DesktopRect;
  client_rect?: DesktopRect;
  screen_rect?: DesktopRect;
  pid?: number;
  tid?: number;
  visible?: boolean;
  enabled?: boolean;
  iconic?: boolean;
  zoomed?: boolean;
  process_image?: string;
}

export interface ProcessInfo {
  pid: number;
  name: string;
  path?: string;
}

export interface DaemonIdentity {
  uuid: string;
  name: string;
  hostname: string;
  version: string;
  deployment: string;
  license: string;
  ecdh_pubkey?: string;
  brand?: { tagline: string; mascot: string; color: string };
}

/** Backend receipt only; neither value of changed proves the desired state. */
export interface DesiredStateReceipt {
  changed: boolean;
  postcondition: 'unverified';
}

function desiredStateReceipt(response: DaemonResponse): DesiredStateReceipt {
  const result = checkedResult(response);
  const changed = result && typeof result === 'object' && !Array.isArray(result)
    ? (result as Record<string, unknown>).changed : undefined;
  if (typeof changed !== 'boolean')
    throw new WinInspectError('E_OUTCOME_UNKNOWN', 'Missing desired-state receipt; observe the target before retrying');
  return { changed, postcondition: 'unverified' };
}

function coordinate(value: number, field: string): number {
  if (!Number.isInteger(value) || value < -2147483648 || value > 2147483647)
    throw new WinInspectError('E_INVALID_ARGUMENT', field + ' must be a signed 32-bit integer in physical desktop pixels');
  return value;
}

export interface DaemonStatus {
  version: string;
  daemon_state: string;
  features: Record<string, boolean>;
}

export interface ControlStatus {
  current_controller: string;
  controller_id: string;
  mode: string;
}

/** A connection-bound daemon control receipt; not a reusable input capability. */
export interface ControlReceipt {
  accepted: true;
  controller: 'agent' | 'script';
  postcondition: 'unverified';
}

function controlRole(value: string): 'agent' | 'script' {
  if (value !== 'agent' && value !== 'script')
    throw new WinInspectError('E_INVALID_ARGUMENT', 'Remote control role must be agent or script; a client cannot claim human authority');
  return value;
}

function controlReceipt(response: DaemonResponse, controller: 'agent' | 'script', taking: boolean): ControlReceipt {
  const result = checkedResult(response);
  if (!result || typeof result !== 'object' || Array.isArray(result) ||
      typeof (result as Record<string, unknown>).ok !== 'boolean')
    throw new WinInspectError('E_OUTCOME_UNKNOWN', 'Missing controller receipt; inspect control status before retrying');
  const details = result as Record<string, unknown>;
  if (details.ok !== true)
    throw new WinInspectError('E_BACKEND_ACTION_UNCONFIRMED', 'Daemon did not confirm the controller request; inspect control status');
  if (taking && details.controller !== controller)
    throw new WinInspectError('E_OUTCOME_UNKNOWN', 'Controller receipt does not match the request; inspect control status');
  return { accepted: true, controller, postcondition: 'unverified' };
}

export class WinInspect {
  private client: DaemonClient;

  constructor(host = '127.0.0.1', port = 1985) {
    this.client = new DaemonClient(host, port);
  }

  async connect(): Promise<void> {
    await this.client.connect();
  }

  async close(): Promise<void> {
    this.client.close();
  }

  // ── Query Methods ─────────────────────────────────────────────────────

  async listWindows(): Promise<WindowInfo[]> {
    const res = await this.client.send('window.listTop');
    return resultArray<WindowInfo>(res);
  }

  async getWindowInfo(hwnd: string): Promise<WindowInfo> {
    const res = await this.client.send('window.getInfo', { hwnd });
    return resultObject<WindowInfo>(res);
  }

  async listChildren(hwnd: string): Promise<WindowInfo[]> {
    const res = await this.client.send('window.listChildren', { hwnd });
    return resultArray<WindowInfo>(res);
  }

  async getWindowTree(hwnd?: string): Promise<Record<string, unknown>[]> {
    const res = await this.client.send('window.getTree', hwnd ? { hwnd } : {});
    return resultArray<Record<string, unknown>>(res);
  }

  async findWindows(titleRegex?: string, classRegex?: string): Promise<WindowInfo[]> {
    const params: Record<string, string> = {};
    if (titleRegex) params.title_regex = titleRegex;
    if (classRegex) params.class_regex = classRegex;
    const res = await this.client.send('window.findRegex', params);
    return resultArray<WindowInfo>(res);
  }

  async getPixel(x: number, y: number): Promise<{ r: number; g: number; b: number; hex: string }> {
    const res = await this.client.send('screen.getPixel', { x: coordinate(x, 'x'), y: coordinate(y, 'y') });
    return resultObject<{ r: number; g: number; b: number; hex: string }>(res);
  }

  async desktopInfo(): Promise<Record<string, unknown>> {
    const res = await this.client.send('screen.desktopInfo');
    return resultObject<Record<string, unknown>>(res);
  }

  async daemonIdentity(): Promise<DaemonIdentity> {
    const res = await this.client.send('daemon.identity');
    return resultObject<DaemonIdentity>(res);
  }

  async daemonHealth(): Promise<Record<string, unknown>> {
    const res = await this.client.send('daemon.health');
    return resultObject<Record<string, unknown>>(res);
  }

  async daemonCapabilities(): Promise<Record<string, unknown>> {
    const res = await this.client.send('daemon.capabilities');
    return resultObject<Record<string, unknown>>(res);
  }

  async daemonStatus(): Promise<DaemonStatus> {
    const res = await this.client.send('daemon.status');
    return resultObject<DaemonStatus>(res);
  }

  async listProcesses(): Promise<ProcessInfo[]> {
    const res = await this.client.send('process.list');
    return resultArray<ProcessInfo>(res);
  }

  async getEnv(): Promise<Record<string, string>> {
    const res = await this.client.send('env.get');
    return resultObject<Record<string, string>>(res);
  }

  async clipRead(): Promise<string> {
    const res = await this.client.send('clipboard.read');
    return resultString(res, 'text');
  }

  async controlStatus(): Promise<ControlStatus> {
    const res = await this.client.send('control.status');
    return resultObject<ControlStatus>(res);
  }

  // ── Mutation Methods ──────────────────────────────────────────────────

  async mouseClick(x: number, y: number, button = 'left'): Promise<boolean> {
    const res = await this.client.send('input.mouseClick', { x: coordinate(x, 'x'), y: coordinate(y, 'y'), button: mouseButton(button) });
    return resultFlag(res, 'sent');
  }

  async mouseDrag(startX: number, startY: number, endX: number, endY: number, button = 'left'): Promise<boolean> {
    const res = await this.client.send('input.mouseDrag', { start_x: coordinate(startX, 'startX'), start_y: coordinate(startY, 'startY'), end_x: coordinate(endX, 'endX'), end_y: coordinate(endY, 'endY'), button: mouseButton(button) });
    return resultFlag(res, 'sent');
  }

  async sendKeys(keys: string): Promise<boolean> {
    const res = await this.client.send('input.hotkey', { keys });
    return resultFlag(res, 'sent');
  }

  async typeText(text: string): Promise<boolean> {
    const res = await this.client.send('input.text', { text });
    return resultFlag(res, 'sent');
  }

  async highlightWindow(hwnd: string): Promise<boolean> {
    const res = await this.client.send('window.highlight', { hwnd });
    return resultFlag(res, 'highlighted');
  }

  async ensureVisible(hwnd: string, visible = true): Promise<DesiredStateReceipt> {
    const res = await this.client.send('window.ensureVisible', { hwnd, visible });
    return desiredStateReceipt(res);
  }

  async ensureForeground(hwnd: string): Promise<DesiredStateReceipt> {
    const res = await this.client.send('window.ensureForeground', { hwnd });
    return desiredStateReceipt(res);
  }

  async executeProcess(path: string, args?: string): Promise<{ pid: number }> {
    const params: Record<string, string> = { command: path };
    if (args) params.args = args;
    const res = await this.client.send('process.execute', params);
    return resultObject<{ pid: number }>(res);
  }

  async killProcess(pid: number): Promise<boolean> {
    const res = await this.client.send('process.kill', { pid });
    return resultFlag(res, 'ok');
  }

  // ── Control Methods ───────────────────────────────────────────────────

  async takeControl(type: 'human' | 'agent' | 'script', id = ''): Promise<ControlReceipt> {
    const controller = controlRole(type);
    if (id !== '')
      throw new WinInspectError('E_INVALID_ARGUMENT', 'Controller identity is bound to the authenticated connection; do not supply an id');
    const res = await this.client.send('control.take', { controller });
    return controlReceipt(res, controller, true);
  }

  async releaseControl(type: 'agent' | 'script'): Promise<ControlReceipt> {
    const controller = controlRole(type);
    const res = await this.client.send('control.release', { controller });
    return controlReceipt(res, controller, false);
  }

  // ── Snapshot Methods ──────────────────────────────────────────────────

  async captureSnapshot(): Promise<string> {
    const res = await this.client.send('snapshot.capture');
    return resultString(res, 'snapshot_id');
  }

  async captureScreen(left: number, top: number, right: number, bottom: number): Promise<string> {
    const region = { left: coordinate(left, 'left'), top: coordinate(top, 'top'),
      right: coordinate(right, 'right'), bottom: coordinate(bottom, 'bottom') };
    if (right <= left || bottom <= top)
      throw new WinInspectError('E_INVALID_ARGUMENT', 'Region right must exceed left and bottom must exceed top');
    const res = await this.client.send('screen.capture', region);
    return resultString(res, 'data_b64');
  }
}
