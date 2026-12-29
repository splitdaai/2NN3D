import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, rm } from 'node:fs/promises';
import { createServer } from 'node:https';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { certificate } from '../certificate.mjs';
import { secret, serveMatch } from './match-server.mjs';

const [, , client, binary, openssl] = process.argv;
const tmp = await mkdtemp(join(tmpdir(), 'nn3d-match-'));
const key = secret();
let game, device, token, playerId, pass, stalled, pendingAt;
let attempts = 0, issued = 0, redeemed = 0;

async function auth(req, res) {
  const response = (data, status = 200) => res.writeHead(status, {
    'Content-Type': 'application/json',
  }).end(JSON.stringify(data));
  assert.equal(req.method, 'POST');
  let text = '';
  for await (const chunk of req) text += chunk;
  const body = JSON.parse(text);
  const bearer = value => assert.ok(req.headers.authorization === 'Bearer ' + value);
  switch (req.url) {
    case '/auth/desktop/start':
      attempts++;
      device = secret();
      return response({ deviceCode: device, code: 'ABCDE-FG234', interval: 1, expiresInMs: 15000 });
    case '/auth/desktop/redeem':
      bearer(device);
      token = secret();
      playerId = secret();
      return response({ token, playerId, address: '0x' + '1'.repeat(40), chainId: 1,
                        expiresInMs: 60000 });
    case '/auth/desktop/pass':
      bearer(token);
      assert.deepEqual(body, { match: 'practice', playerId });
      assert.equal(game.peers.size, 1);
      assert.equal(++issued, attempts);
      assert.ok(attempts < 6, 'no pass may be issued after TLS failure');
      pass = secret();
      return response({ pass, expiresInMs: 30000 });
    case '/auth/match/redeem':
      bearer(key);
      assert.ok(body.match === 'practice' && body.pass === pass);
      assert.equal(++redeemed, issued);
      if (attempts === 2) {
        const old = playerId;
        stalled = () => response({ playerId: old });
        pendingAt = Date.now();
        for (const peer of game.peers) peer.destroy();
        return;
      }
      if (attempts === 3) {
        // A blocking server would wait for the first request's five-second timeout.
        assert.ok(Date.now() - pendingAt < 4500, 'pending redemption stopped other ticks');
        stalled();
      }
      if (attempts === 4) return response({ playerId }, 410);
      if (attempts === 5) return response({ playerId: secret() });
      return response({ playerId });
    case '/auth/desktop/logout':
      bearer(token);
      return response({});
    default:
      assert.fail('unexpected request');
  }
}

const site = createServer();
try {
  const tls = await certificate(tmp, openssl, 'site', 'IP:127.0.0.1');
  const other = await certificate(tmp, openssl, 'other', 'IP:127.0.0.1');
  site.setSecureContext(tls);
  site.on('request', auth);
  site.listen(0, '127.0.0.1');
  await once(site, 'listening');
  game = await serveMatch(binary, site, tls.file, key);
  const port = String(site.address().port);
  const child = spawn(client, ['https://127.0.0.1:' + port, port, tls.file, other.file], {
    env: { ...process.env, NO_PROXY: '*', no_proxy: '*' }, stdio: 'inherit', timeout: 25000,
  });
  const [code] = await once(child, 'close');
  assert.equal(code, 0, 'attempt ' + attempts + ', issued ' + issued + ', redeemed ' + redeemed);
  assert.deepEqual([attempts, issued, redeemed], [6, 5, 5]);
} finally {
  site.close();
  site.closeAllConnections();
  await game?.close();
  await rm(tmp, { recursive: true, force: true });
}
