// Disposable TLS terminator shared by the native client and browser tests.
// Only WebSocket upgrade headers reach the private listener, never the browser cookie.
import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { connect } from 'node:net';

export const secret = () => randomBytes(32).toString('base64url');

export async function serveMatch(binary, site, ca, key) {
  const origin = 'https://127.0.0.1:' + site.address().port;
  const processEnv = { ...process.env, NO_PROXY: '*', no_proxy: '*', MATCH_PORT: '0',
    MATCH_KEY: key, MATCH_ID: 'practice', AUTH_ORIGIN: origin, MATCH_CA_FILE: ca };
  const child = spawn(binary, [], { env: processEnv, stdio: ['ignore', 'pipe', 'inherit'] });
  const closed = once(child, 'exit');
  const port = await Promise.race([
    once(child.stdout, 'data').then(([chunk]) => Number(chunk.toString())),
    closed.then(() => 0),
  ]);
  if (!port) throw new Error('Match server startup failed');
  const peers = new Set();
  site.on('upgrade', (request, socket, head) => {
    if (request.url !== '/' || request.headers.origin !== origin) return socket.destroy();
    const upstream = connect(port, '127.0.0.1');
    peers.add(socket);
    socket.on('close', () => { peers.delete(socket); upstream.destroy(); });
    socket.on('error', () => upstream.destroy());
    upstream.on('error', () => socket.destroy());
    upstream.write([
      'GET / HTTP/1.1', 'Host: ' + request.headers.host, 'Origin: ' + request.headers.origin,
      'Upgrade: websocket', 'Connection: Upgrade', 'Sec-WebSocket-Version: 13',
      'Sec-WebSocket-Key: ' + request.headers['sec-websocket-key'], '', ''
    ].join('\r\n'));
    if (head.length) upstream.write(head);
    socket.pipe(upstream).pipe(socket);
  });
  return {
    peers,
    async close() {
      for (const peer of peers) peer.destroy();
      child.kill();
      const [code] = await closed;
      if (code !== 0) throw new Error('Match server exited abnormally');
    },
  };
}
