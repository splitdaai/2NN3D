import { execFileSync } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, readFile, readdir, rm } from 'node:fs/promises';
import { createServer } from 'node:https';
import { tmpdir } from 'node:os';
import { extname, join, resolve } from 'node:path';
import { createAuthServer } from '../../server.mjs';
import { bundle } from '../build.mjs';

const types = { '.js': 'text/javascript', '.wasm': 'application/wasm', '.css': 'text/css' };
const gameFile = resolve('../../../examples/rover/dogeos.json');
const script = resolve(process.env.GAME_SCRIPT || '../../../build-web/examples/rover/rover.js');
export const game = JSON.parse(await readFile(gameFile));

export async function site(fixture) {
  const tmp = await mkdtemp(join(tmpdir(), 'dogeos-test-'));
  const outdir = join(tmp, 'www');
  const server = createServer();
  async function close() {
    server.close();
    server.closeAllConnections();
    await rm(tmp, { recursive: true, force: true });
  }
  try {
    execFileSync('openssl', ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
      '-subj', '/CN=localhost', '-keyout', 'key.pem', '-out', 'cert.pem'],
      { cwd: tmp, stdio: 'ignore' });
    const key = await readFile(join(tmp, 'key.pem'));
    const cert = await readFile(join(tmp, 'cert.pem'));
    server.setSecureContext({ key, cert });
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const origin = 'https://127.0.0.1:' + server.address().port;
    await bundle({ gameFile, script, origin, clientId: 'browser-test', outdir, fixture });
    const files = new Set((await readdir(outdir)).map(name => '/' + name));
    const auth = createAuthServer({ game, origin, key, cert });
    server.on('request', async (req, res) => {
      if (req.url.startsWith('/auth/')) return auth.emit('request', req, res);
      const path = new URL(req.url, origin).pathname;
      if (!files.has(path)) return res.writeHead(404).end();
      const type = [game.webPath, game.pairPath].includes(path) ? 'text/html' :
        types[extname(path)] ?? 'application/octet-stream';
      res.writeHead(200, { 'Content-Type': type });
      res.end(await readFile(join(outdir, path)));
    });
    return { origin, close };
  } catch (error) {
    await close();
    throw error;
  }
}
