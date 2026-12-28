#!/usr/bin/env node
/**
 * WinInspect MCP Relay — main entry point.
 *
 * Connects to the WinInspect daemon and exposes methods as MCP tools.
 * Uses the official @modelcontextprotocol/sdk.
 */
import { Server } from '@modelcontextprotocol/sdk/server/index.js';
import { StdioServerTransport } from '@modelcontextprotocol/sdk/server/stdio.js';
import { createRequire } from 'node:module';
import {
  CallToolRequestSchema,
  ListToolsRequestSchema,
  McpError,
  ErrorCode,
} from '@modelcontextprotocol/sdk/types.js';
import { DaemonClient } from './daemon-client.js';
import { ToolExecutor } from './executor.js';
import { TOOL_DEFINITIONS, SafetyTier, advertisedTool } from './tools.js';

const packageMetadata: { name: string; version: string } =
  createRequire(import.meta.url)('../package.json');
const args = process.argv.slice(2);
if (args.length === 1 && (args[0] === '--help' || args[0] === '-h')) {
  console.log(`Usage: wininspect-mcp [--help | --version]

Expose WinInspect tools to an MCP host over standard input/output.
Start without arguments when configuring an MCP host. Diagnostics use stderr.

Environment:
  WININSPECT_HOST  Daemon hostname or address (default: 127.0.0.1)
  WININSPECT_PORT  Daemon TCP port, 1-65535 (default: 1985)

tools/list works while the daemon is offline. A tool call validates its arguments
before attempting one connection and never replays a failed request.
This transport requires an explicitly admitted synthetic or legacy endpoint;
authenticated nonce exchange and mTLS are not implemented by this client.`);
  process.exit(0);
}
if (args.length === 1 && args[0] === '--version') {
  console.log(`${packageMetadata.name} ${packageMetadata.version}`);
  process.exit(0);
}
if (args.length !== 0) {
  console.error('Unexpected arguments. Use wininspect-mcp --help for usage');
  process.exit(2);
}

const DAEMON_HOST = process.env.WININSPECT_HOST || '127.0.0.1';
const DAEMON_PORT = Number(process.env.WININSPECT_PORT || '1985');
if (!Number.isInteger(DAEMON_PORT) || DAEMON_PORT < 1 || DAEMON_PORT > 65535) {
  console.error('[FATAL] WININSPECT_PORT must be an integer between 1 and 65535');
  process.exit(2);
}

class WinInspectMcpServer {
  private server: Server;
  private executor: ToolExecutor;

  constructor() {
    this.server = new Server(
      { name: packageMetadata.name, version: packageMetadata.version },
      { capabilities: { tools: {} } }
    );

    this.executor = new ToolExecutor(new DaemonClient(DAEMON_HOST, DAEMON_PORT));

    this.setupToolHandlers();
    this.setupErrorHandling();
  }

  private setupErrorHandling(): void {
    // Transport errors can contain tool arguments or received data. Keep stderr bounded.
    this.server.onerror = () => console.error('[MCP Error] Request failed; inspect the tool error result');
    const shutdown = async () => {
      this.executor.close();
      await this.server.close();
      process.exit(0);
    };
    process.on('SIGINT', shutdown);
    process.on('SIGTERM', shutdown);
    process.stdin.on('end', () => this.executor.close());
  }

  private setupToolHandlers(): void {
    // List available tools
    this.server.setRequestHandler(ListToolsRequestSchema, async () => ({
      tools: TOOL_DEFINITIONS.map(advertisedTool),
    }));

    // Call a tool
    this.server.setRequestHandler(CallToolRequestSchema, async (request) => {
      const toolName = request.params.name;
      const args = request.params.arguments ?? {};

      const toolDef = TOOL_DEFINITIONS.find((t) => t.name === toolName);
      if (!toolDef) {
        throw new McpError(ErrorCode.MethodNotFound, 'Unknown tool; call tools/list to discover supported names');
      }

      // An annotation is advisory, not authorization. The daemon enforces
      // policy. Never serialize raw tool arguments into audit or notification.
      if (toolDef.tier === SafetyTier.RequiresConfirmation) {
        console.error(`[AUDIT] Tier 2 request: ${toolName}`);
      }

      return await this.executor.execute(toolDef, args);
    });
  }

  async run(): Promise<void> {
    // Keep discovery available while the daemon is offline. Tool calls attempt one
    // bounded connection and return E_NOT_DISPATCHED if it cannot be established.
    const transport = new StdioServerTransport();
    await this.server.connect(transport);
    console.error('[INFO] WinInspect MCP relay running on stdio');
  }
}

const server = new WinInspectMcpServer();
server.run().catch(() => {
  console.error('[FATAL] Could not start the MCP stdio transport');
  process.exitCode = 1;
});
