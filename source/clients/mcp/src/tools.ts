/**
 * MCP tool definitions for the WinInspect daemon.
 *
 * Follows the safety tier classification from docs/mcp-control-hierarchy.md:
 *   Tier 1: Read-only discovery category; availability is determined by the daemon.
 *   Tier 2: Mutating/sensitive request; host review and daemon policy still apply.
 *   Tier 3: Excluded (not exposed)
 */

export enum SafetyTier {
  AlwaysAvailable = 1,
  RequiresConfirmation = 2,
}

export interface ToolDefinition {
  name: string;
  description: string;
  daemonMethod: string;
  tier: SafetyTier;
  inputSchema: {
    type: 'object';
    properties: Record<string, unknown>;
    required?: string[];
  };
}

// Coordinates are physical desktop pixels and may be negative on a multi-display desktop.
// Advertise exactly the signed integer contract enforced before dispatch.
function coordinate(description: string) {
  return { type: 'integer', minimum: -2147483648, maximum: 2147483647,
    description: description + ' in physical desktop pixels (negative values are allowed)' };
}

export const TOOL_DEFINITIONS: ToolDefinition[] = [
  // ── Tier 1: Always Available ────────────────────────────────────────────
  {
    name: 'list_windows',
    description: 'List all top-level windows on the desktop',
    daemonMethod: 'window.listTop',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {},
    },
  },
  {
    name: 'get_window_info',
    description: 'Get detailed information about a specific window',
    daemonMethod: 'window.getInfo',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {
        hwnd: { type: 'string', description: 'Window handle (hex format, e.g. 0x1234)' },
      },
      required: ['hwnd'],
    },
  },
  {
    name: 'get_window_children',
    description: 'List child windows of a given window',
    daemonMethod: 'window.listChildren',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {
        hwnd: { type: 'string', description: 'Parent window handle' },
      },
      required: ['hwnd'],
    },
  },
  {
    name: 'get_window_tree',
    description: 'Inspect the window tree rooted at a window or the desktop. A window handle is an observation, not a persistent target identity',
    daemonMethod: 'window.getTree',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {
        hwnd: { type: 'string', description: 'Root window handle (optional, defaults to desktop)' },
      },
    },
  },
  {
    name: 'find_windows',
    description: 'Find windows matching a title or class regex pattern',
    daemonMethod: 'window.findRegex',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {
        title_regex: { type: 'string', description: 'Regex pattern to match window titles' },
        class_regex: { type: 'string', description: 'Regex pattern to match window class names' },
      },
    },
  },
  {
    name: 'screen_info',
    description: 'Get desktop information including resolution, DPI, and monitor count',
    daemonMethod: 'screen.desktopInfo',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {},
    },
  },
  {
    name: 'get_pixel',
    description: 'Get the color of a pixel at specific screen coordinates',
    daemonMethod: 'screen.getPixel',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {
        x: coordinate('X coordinate'),
        y: coordinate('Y coordinate'),
      },
      required: ['x', 'y'],
    },
  },
  {
    name: 'daemon_identity',
    description: 'Get the daemon identity including version, name, and license info',
    daemonMethod: 'daemon.identity',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {},
    },
  },
  {
    name: 'daemon_health',
    description: 'Read daemon health. Query daemon_capabilities separately for feature availability; neither response grants action authority',
    daemonMethod: 'daemon.health',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {},
    },
  },
  {
    name: 'daemon_capabilities',
    description: 'Read daemon capabilities (features, OS, hardware info). Feature availability is separate from permission to perform an action',
    daemonMethod: 'daemon.capabilities',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {},
    },
  },
  {
    name: 'process_list',
    description: 'List all running processes',
    daemonMethod: 'process.list',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {},
    },
  },
  {
    name: 'get_window_zorder',
    description: 'Get the Z-order of a window',
    daemonMethod: 'window.getZOrder',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {
        hwnd: { type: 'string', description: 'Window handle' },
      },
      required: ['hwnd'],
    },
  },
  {
    name: 'daemon_status',
    description: 'Get daemon status including running state and feature availability',
    daemonMethod: 'daemon.status',
    tier: SafetyTier.AlwaysAvailable,
    inputSchema: {
      type: 'object',
      properties: {},
    },
  },

  // ── Tier 2: Requires Confirmation ───────────────────────────────────────
  {
    name: 'mouse_click',
    description: 'Send a mouse click at physical desktop coordinates. Confirm the target immediately before dispatch and inspect the result afterward',
    daemonMethod: 'input.mouseClick',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        x: coordinate('X coordinate'),
        y: coordinate('Y coordinate'),
        button: { type: 'string', description: 'Mouse button (left, right, middle)', enum: ['left', 'right', 'middle'] },
      },
      required: ['x', 'y'],
    },
  },
  {
    name: 'type_text',
    description: 'Send text to the currently focused window. Confirm the focused target immediately before dispatch and inspect the result afterward; focus can change',
    daemonMethod: 'input.text',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        text: { type: 'string', description: 'Text to type' },
      },
      required: ['text'],
    },
  },
  {
    name: 'send_keys',
    description: 'Send a keyboard shortcut (e.g. Ctrl+C, Alt+Tab)',
    daemonMethod: 'input.hotkey',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        keys: { type: 'string', description: 'Key combination (e.g. "Ctrl+C", "Alt+Tab")' },
      },
      required: ['keys'],
    },
  },
  {
    name: 'mouse_drag',
    description: 'Drag the mouse from one point to another',
    daemonMethod: 'input.mouseDrag',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        start_x: coordinate('Starting X coordinate'),
        start_y: coordinate('Starting Y coordinate'),
        end_x: coordinate('Ending X coordinate'),
        end_y: coordinate('Ending Y coordinate'),
        button: { type: 'string', description: 'Mouse button', enum: ['left', 'right', 'middle'] },
      },
      required: ['start_x', 'start_y', 'end_x', 'end_y'],
    },
  },
  {
    name: 'highlight_window',
    description: 'Visually highlight a window on the screen',
    daemonMethod: 'window.highlight',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        hwnd: { type: 'string', description: 'Window handle to highlight' },
      },
      required: ['hwnd'],
    },
  },
  {
    name: 'ensure_visible',
    description: 'Request a window visibility change; verify actual visibility separately',
    daemonMethod: 'window.ensureVisible',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        hwnd: { type: 'string', description: 'Window handle' },
        visible: { type: 'boolean', description: 'Desired visibility (defaults to true)' },
      },
      required: ['hwnd'],
    },
  },
  {
    name: 'ensure_foreground',
    description: 'Request a foreground change. The returned changed flag is not proof of the foreground postcondition; inspect the target again',
    daemonMethod: 'window.ensureForeground',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        hwnd: { type: 'string', description: 'Window handle' },
      },
      required: ['hwnd'],
    },
  },
  {
    name: 'process_execute',
    description: 'Execute a program or command',
    daemonMethod: 'process.execute',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        path: { type: 'string', description: 'Path to executable' },
        args: { type: 'string', description: 'Command line arguments' },
      },
      required: ['path'],
    },
  },
  {
    name: 'image_find',
    description: 'Find an image on the screen by matching a base64-encoded bitmap',
    daemonMethod: 'image.match',
    tier: SafetyTier.RequiresConfirmation,
    inputSchema: {
      type: 'object',
      properties: {
        sub_image_b64: { type: 'string', description: 'Base64-encoded bitmap to search for' },
        left: coordinate('Region left'),
        top: coordinate('Region top'),
        right: coordinate('Region right (exclusive)'),
        bottom: coordinate('Region bottom (exclusive)'),
      },
      required: ['sub_image_b64', 'left', 'top', 'right', 'bottom'],
    },
  },
];


import type { DaemonResponse } from './daemon-client.js';
import type { CallToolResult } from '@modelcontextprotocol/sdk/types.js';

export interface ToolResult extends CallToolResult {
  isError?: boolean;
  content: Array<{ type: 'text'; text: string }>;
}
export function toolResult(response: DaemonResponse): ToolResult {
  if (response.ok !== true) {
    return {
      isError: true,
      content: [{ type: 'text', text: JSON.stringify({
        ok: false,
        error: {
          code: response.error?.code ?? 'E_DAEMON_REJECTED',
          message: response.error?.message ?? response.error_message ?? 'Daemon rejected request',
          ...(response.error && Object.hasOwn(response.error, 'data')
            ? { data: response.error.data } : {}),
        },
      }) }],
    };
  }
  if (response.result === undefined) return unknownToolOutcome();
  return { content: [{ type: 'text', text: JSON.stringify(response.result, null, 2) }] };
}
// Transport rejection may occur after dispatch. Never promise nonexecution.
export function unknownToolOutcome(): ToolResult {
  return toolResult({ ok: false, error: {
    code: 'E_OUTCOME_UNKNOWN', message: 'Request outcome unknown; verify before retrying',
  } });
}

export type PreparedArguments =
  | { ok: true; params: Record<string, unknown> }
  | { ok: false; result: ToolResult };

function invalidArguments(message: string): PreparedArguments {
  return { ok: false, result: toolResult({ ok: false, error: {
    code: 'E_INVALID_ARGUMENT', message,
  } }) };
}

// Only declared parameters can reach the daemon. Never echo argument values
// in a validation error, or treat schema validation as authorization.
export function prepareToolArguments(tool: ToolDefinition, args: unknown): PreparedArguments {
  if (!args || typeof args !== 'object' || Array.isArray(args))
    return invalidArguments('Arguments must be an object matching this tool inputSchema');
  const record = args as Record<string, unknown>;
  const params: Record<string, unknown> = {};
  for (const name of tool.inputSchema.required ?? []) {
    if (!Object.prototype.hasOwnProperty.call(record, name))
      return invalidArguments('Missing required field: ' + name);
  }
  for (const [name, value] of Object.entries(record)) {
    if (!Object.prototype.hasOwnProperty.call(tool.inputSchema.properties, name))
      return invalidArguments('Only fields declared in this tool inputSchema are accepted');
    const schema = tool.inputSchema.properties[name] as { type?: string; enum?: unknown[] };
    const expectedType = schema.type === 'integer' ? 'number' : schema.type;
    if (typeof value !== expectedType)
      return invalidArguments(name + ' must have type ' + schema.type);
    if (typeof value === 'number' &&
        (!Number.isInteger(value) || value < -2147483648 || value > 2147483647))
      return invalidArguments(name + ' must be an integer between -2147483648 and 2147483647');
    if (schema.enum && !schema.enum.includes(value))
      return invalidArguments(name + ' must be one of the values declared in inputSchema');
    params[name] = value;
  }
  if (tool.daemonMethod === 'input.mouseClick' || tool.daemonMethod === 'input.mouseDrag') {
    const buttons: Record<string, number> = { left: 0, right: 1, middle: 2 };
    params.button = buttons[(params.button as string | undefined) ?? 'left'];
  }
  if (tool.daemonMethod === 'process.execute') {
    params.command = params.path;
    delete params.path;
  }
  if (tool.daemonMethod === 'window.ensureVisible') params.visible = params.visible ?? true;
  if (tool.daemonMethod === 'image.match' &&
      (!(Number(params.right) > Number(params.left)) || !(Number(params.bottom) > Number(params.top))))
    return invalidArguments('Region right must exceed left and bottom must exceed top');
  return { ok: true, params };
}

// Backend result flags are not interchangeable with the outer RPC envelope.
export function methodToolResult(tool: ToolDefinition, response: DaemonResponse): ToolResult {
  if (response.ok !== true) return toolResult(response);
  const arrays = ['window.listTop', 'window.listChildren', 'window.getTree',
    'window.findRegex', 'process.list'];
  const valid = arrays.includes(tool.daemonMethod) ? Array.isArray(response.result)
    : response.result !== null && typeof response.result === 'object' && !Array.isArray(response.result);
  if (!valid) return tool.tier === SafetyTier.RequiresConfirmation ? unknownToolOutcome()
    : toolResult({ ok: false, error: { code: 'E_INVALID_RESPONSE',
      message: 'Daemon result does not match the requested observation; inspect connection and version before retrying' } });
  const flags: Record<string, string> = {
    'input.mouseClick': 'sent', 'input.mouseDrag': 'sent', 'input.text': 'sent',
    'input.hotkey': 'sent', 'window.highlight': 'highlighted',
    'window.ensureVisible': 'changed', 'window.ensureForeground': 'changed',
  };
  const flag = flags[tool.daemonMethod];
  if (!flag) return toolResult(response);
  const value = response.result && typeof response.result === 'object' && !Array.isArray(response.result)
    ? (response.result as Record<string, unknown>)[flag] : undefined;
  if (typeof value !== 'boolean') return unknownToolOutcome();
  // changed:false might mean already satisfied OR a backend no-op. Neither
  // case proves the desired state. Require a fresh authorized observation.
  if (flag === 'changed') return {
    content: [{ type: 'text', text: JSON.stringify({
      changed: value, postcondition: 'unverified',
      next: 'Observe the target again before claiming convergence',
    }) }],
  };
  if (!value) return toolResult({ ok: false, error: {
    code: 'E_BACKEND_ACTION_UNCONFIRMED',
    message: 'Backend did not confirm the requested action; observe before retrying',
  } });
  return toolResult(response);
}


// Discovery describes a client surface, not current daemon availability or authority.
// Explicit hints help a host present actions, but are never used as policy.
export function advertisedTool(tool: ToolDefinition) {
  const readOnly = tool.tier === SafetyTier.AlwaysAvailable;
  return {
    name: tool.name,
    title: tool.name.split('_').map(word => word[0].toUpperCase() + word.slice(1)).join(' '),
    description: tool.description + (readOnly
      ? '. Read-only observation; availability and access remain daemon-controlled.'
      : '. Host review and daemon authorization are required. Do not automatically replay an unknown outcome.'),
    inputSchema: { ...tool.inputSchema, additionalProperties: false as const },
    annotations: { readOnlyHint: readOnly, destructiveHint: !readOnly,
      idempotentHint: readOnly, openWorldHint: true },
  };
}
