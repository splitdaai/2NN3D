import { certificate } from '../../../../tests/certificate.mjs';
import { secret, serveMatch } from '../../../../tests/net/match-server.mjs';
import { once } from 'node:events';
import { mkdtemp, readFile, readdir, rm } from 'node:fs/promises';
import { createServer } from 'node:https';
import { tmpdir } from 'node:os';
import { extname, join, resolve } from 'node:path';
import { createShop } from '../../shop.mjs';
import { createAuthServer } from '../../server.mjs';
import { bundle } from '../build.mjs';

const types = { '.js': 'text/javascript', '.wasm': 'application/wasm', '.css': 'text/css' };
const gameFile = resolve('../../../examples/rover/dogeos.json');
const script = resolve(process.env.GAME_SCRIPT || '../../../build-web/examples/rover/rover.js');
export const game = JSON.parse(await readFile(gameFile));

// No chain access. Settle only a transaction recorded by the fixture wallet.
function testShop(state) {
  const policy = {
    itemId: game.itemId, name: 'Trail badge', chainId: game.chainId,
    recipient: state.recipient, valueWei: '10000000000000000', confirmations: 3,
  };
  const chain = {
    owns: async () => state.owner,
    async settlement({ hash, address, orderId }) {
      const tx = state.submitted;
      if (!state.settled) return 'pending';
      if (hash !== '0x' + 'ab'.repeat(32) || tx?.data !== orderId || tx.from !== address ||
          tx.to !== policy.recipient || Number(tx.chainId) !== policy.chainId ||
          BigInt(tx.value) !== BigInt(policy.valueWei)) return 'mismatch';
      return 'settled';
    },
  };
  return createShop({ game, policy, database: ':memory:', chain });
}

export async function site(fixture, options = {}) {
  const tmp = await mkdtemp(join(tmpdir(), 'dogeos-test-'));
  const outdir = join(tmp, 'www');
  const server = createServer();
  let match;
  const state = { owner: true, settled: false, recipient: '0x' + '12'.repeat(20) };
  const shop = options.shop ? testShop(state) : undefined;
  const redemptions = [];
  async function close() {
    server.close();
    server.closeAllConnections();
    await match?.close();
    shop?.close();
    await rm(tmp, { recursive: true, force: true });
  }
  try {
    const { file, key, cert } = await certificate(tmp, 'openssl', 'site', 'IP:127.0.0.1');
    server.setSecureContext({ key, cert });
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const origin = 'https://127.0.0.1:' + server.address().port;
    await bundle({ gameFile, script, origin, clientId: 'browser-test', outdir, fixture });
    const files = new Set((await readdir(outdir)).map(name => '/' + name));
    const matchKeys = { practice: secret() };
    async function startMatch(binary) {
      match = await serveMatch(binary, server, file, matchKeys.practice);
      return match;
    }
    const auth = createAuthServer({ game, origin, key, cert, matchKeys, shop });
    server.on('request', async (req, res) => {
      if (req.url === '/auth/match/redeem')
        res.on('finish', () => redemptions.push(res.statusCode));
      if (req.url.startsWith('/auth/')) return auth.emit('request', req, res);
      const path = new URL(req.url, origin).pathname;
      if (!files.has(path)) return res.writeHead(404).end();
      const type = [game.webPath, game.pairPath].includes(path) ? 'text/html' :
        types[extname(path)] ?? 'application/octet-stream';
      res.writeHead(200, { 'Content-Type': type });
      res.end(await readFile(join(outdir, path)));
    });
    return { origin, close, redemptions, startMatch, shop: state };
  } catch (error) {
    await close();
    throw error;
  }
}
