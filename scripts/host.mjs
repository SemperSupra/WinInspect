import assert from 'node:assert/strict';
import {WinInspect} from 'wininspect';
import {Client} from '@modelcontextprotocol/sdk/client/index.js';
import {StdioClientTransport} from '@modelcontextprotocol/sdk/client/stdio.js';

const [kind, port, mode] = process.argv.slice(2);
if (kind === 'sdk') {
  const app = new WinInspect('127.0.0.1', Number(port));
  try {
    if (mode === 'nonce') await assert.rejects(app.connect());
    else {
      await app.connect();
      assert.equal((await app.daemonHealth()).sample, 73);
    }
  } finally { await app.close(); }
} else {
  const host = new Client({name: 'public-loopback', version: '1.0.0'});
  const transport = new StdioClientTransport({
    command: process.execPath, args: ['node_modules/wininspect-mcp/dist/index.js'],
    env: {...process.env, WININSPECT_HOST:'127.0.0.1', WININSPECT_PORT:port}
  });
  try {
    await host.connect(transport);
    const tools = (await host.listTools()).tools;
    assert.equal(tools.filter(t => t.name === 'daemon_health').length, 1);
    const reply = await host.callTool({name:'daemon_health', arguments:{}});
    const result = JSON.parse(reply.content[0].text);
    if (mode === 'nonce') {
      assert.equal(reply.isError, true);
      assert.equal(result.error.code, 'E_NOT_DISPATCHED');
    } else {
      assert.ok(!reply.isError);
      assert.equal(result.sample, 73);
    }
  } finally { await host.close(); }
}
