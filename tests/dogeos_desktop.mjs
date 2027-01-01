// Drive the real C adapter over loopback TLS. No wallet, npm packages or global trust changes.
import { certificate } from './certificate.mjs';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { mkdtemp, rm } from 'node:fs/promises';
import { createServer } from 'node:https';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [, , program, openssl] = process.argv;
const tmp = await mkdtemp(join(tmpdir(), 'nn3d-https-'));
const secret = () => randomBytes(32).toString('base64url');

async function run(tls, name, scenario, expected) {
  const device = secret();
  const token = secret();
  const replacement = secret();
  // A check starts after 30 s. Allow transient errors to last to the deadline, but
  // fail a client that keeps the session alive after a later, longer lifetime.
  const keep = ['session-drop', 'session-busy', 'session-limit', 'session-longer'].includes(name);
  const session = {
    address: '0x' + '1'.repeat(40), chainId: 1,
    playerId: 'abcdefghijklmnopqrstuvwxyz0123456789ABCDEFG',
    expiresInMs: name === 'session-expiry' ? 400 : keep ? 34000 : 3600000,
  };
  const routes = [];
  // Expected waits in ms. Losses back off up to 10 s, but never shorten a service interval.
  const waits = {
    recover: [2000, 4000, 8000, 10000, 2000],
    'long-interval': [11000, 11000],
    success: [1000, 2000, 6000],
  }[name];
  let client, start, poll, quit, output = '', connections = 0;
  const server = createServer(tls, async (req, res) => {
    // Boolean checks keep Node assertion diagnostics free of raw headers and bodies.
    assert.ok(req.method === 'POST' && req.headers['content-type'] === 'application/json');
    assert.ok(!req.headers.origin && !req.headers.cookie && !req.headers['sec-fetch-site']);
    assert.ok(req.url.startsWith('/auth/desktop/'));
    const route = req.url.slice('/auth/desktop/'.length);
    assert.ok(['start', 'redeem', 'cancel', 'session', 'logout'].includes(route));
    const second = name === 'replace' && routes.length >= 2;
    const sessionRoute = route === 'logout' || route === 'session';
    const credential = sessionRoute ? token : second ? replacement : device;
    const auth = route === 'start' ? undefined : 'Bearer ' + credential;
    assert.ok(req.headers.authorization === auth);
    let body = '';
    for await (const chunk of req) body += chunk;
    assert.ok(body === '{}');
    routes.push(route);
    function send(status, data, headers = {}) {
      res.writeHead(status, { 'Content-Type': 'application/json', ...headers });
      res.end(JSON.stringify(data));
    }
    if ((name === 'quit-poll' && route === 'redeem') ||
        (name === 'quit-cancel' && route === 'cancel')) {
      quit = performance.now();
      if (route === 'redeem') client.stdin.write('S');
      return; // Leave the request open until the client interrupts it.
    }
    if ((name === 'replace' && !second && route === 'start') ||
        (name === 'late' && route === 'redeem')) {
      client.stdin.write('S');
      await once(client.stdout, 'data');
    }
    if (route === 'start') {
      if (name === 'redirect') return send(307, {}, { Location: '/auth/desktop/start' });
      if (name === 'oversize') return send(200, { data: 'x'.repeat(5000) });
      start = performance.now();
      return send(200, {
        code: name === 'bad-code' ? 'BAD' : 'ABCDE-FG234', deviceCode: credential,
        expiresInMs: name === 'timeout' ? 400 : waits ? 35000 : 15000,
        interval: waits ? waits[0] / 1000 : 1,
        page: 'https://unrelated.invalid/',
      });
    }
    const now = performance.now();
    if (route === 'session') {
      assert.ok(now - poll >= 29900, 'early session check');
      if (name === 'session-drop') return res.destroy();
      if (name === 'item-refresh') return send(200, { ...session, itemId: 'badge' });
      if (name === 'session-busy' || name === 'item-busy') return send(503, { error: 'busy' });
      if (name === 'session-limit') return send(429, {}, { 'Retry-After': '60' });
      if (name === 'session-401') return send(401, { error: 'unauthorized' });
      if (name === 'session-other') return send(200, { ...session, playerId: 'B'.repeat(43) });
      return send(200, { ...session, expiresInMs: 3600000 });
    }
    if (route === 'logout' && keep)
      assert.ok(now - poll >= session.expiresInMs - 250, 'premature session expiry');
    if (route !== 'redeem') return send(200, {});
    const elapsed = now - (poll ?? start);
    const interval = waits ? waits[routes.length - 2] : poll ? 2000 : 1000;
    assert.ok(elapsed >= interval - 20, name + ' early redemption');
    poll = now;
    if (name === 'recover') {
      assert.ok(elapsed < interval + 2000, 'outage delay exceeded the cap or did not reset');
      if (routes.length <= 4) return res.destroy();
      if (routes.length === 5) return send(202, { status: 'pending' });
    }
    if (name === 'deny') return send(403, { error: 'denied' });
    if (name === 'replay') return send(410, { error: 'invalid_pair' });
    if (routes.length === 2) {
      if (name === 'drop' || name === 'lost' || name === 'long-interval') return res.destroy();
      if (name === 'busy') return send(503, { error: 'busy' }, { 'Retry-After': '2' });
      if (name === 'hang') return; // Force libcurl's transfer timeout.
    }
    if (name === 'lost') return send(410, { error: 'invalid_pair' });
    if (name === 'hang') assert.ok(now - start >= 7900, 'no backoff after timeout');
    if (name === 'success') {
      if (routes.length === 2) return send(202, { status: 'pending' }, { 'Retry-After': '2' });
      if (routes.length === 3) return send(429, { error: 'slow_down' }, { 'Retry-After': '2' });
    }
    if (name === 'wrong-chain') session.chainId++;
    if (name === 'missing-address') delete session.address;
    if (name === 'echo') session.playerId = device;
    const itemId = ['item-revoke', 'item-busy'].includes(name) ? 'badge' : undefined;
    send(200, { ...session, token, itemId });
  });
  server.on('connection', () => ++connections);
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  try {
    const origin = 'https://127.0.0.1:' + server.address().port;
    client = spawn(program, [origin, tls.file, scenario], {
      timeout: 44000, env: { ...process.env, NO_PROXY: '*', no_proxy: '*' },
    });
    for (const stream of [client.stdout, client.stderr]) {
      stream.on('data', chunk => { output += chunk; });
    }
    const [code] = await once(client, 'close');
    if (quit !== undefined)
      assert.ok(performance.now() - quit < 1500, name + ' waited for the request timeout');
    for (const value of [device, token, replacement]) assert.ok(!output.includes(value));
    assert.equal(code, 0, name + ' ' + output);
    assert.deepEqual(routes, expected.split(' ').filter(Boolean), name);
    if (!expected) assert.ok(connections > 0, 'expected TLS refusal before any HTTP request');
    console.log('passed', name);
  } finally {
    server.close();
    server.closeAllConnections();
  }
}

try {
  const valid = await certificate(tmp, openssl, 'site', 'IP:127.0.0.1');
  const wrongHost = await certificate(tmp, openssl, 'other', 'DNS:localhost');
  await run(valid, 'untrusted', 'untrusted', '');
  await run(wrongHost, 'hostname', 'failure', '');
  await run(valid, 'redirect', 'failure', 'start');
  await run(valid, 'oversize', 'failure', 'start');
  await run(valid, 'bad-code', 'failure', 'start cancel');
  await run(valid, 'replace', 'replace', 'start cancel start cancel');
  await run(valid, 'shutdown', 'shutdown', 'start cancel');
  // Each child has its own server and credentials. Exercise the real 30 s timer in parallel.
  await Promise.all([
    run(valid, 'timeout', 'timeout', 'start cancel'),
    run(valid, 'deny', 'deny', 'start redeem'),
    run(valid, 'replay', 'expired', 'start redeem'),
    run(valid, 'late', 'late', 'start redeem logout'),
    run(valid, 'quit-poll', 'quit', 'start redeem'),
    run(valid, 'quit-cancel', 'shutdown', 'start cancel'),
    run(valid, 'recover', 'success', 'start redeem redeem redeem redeem redeem logout'),
    run(valid, 'lost', 'expired', 'start redeem redeem'),
    run(valid, 'echo', 'invalid', 'start redeem logout'),
    run(valid, 'wrong-chain', 'invalid', 'start redeem logout'),
    run(valid, 'missing-address', 'invalid', 'start redeem logout'),
    run(valid, 'session-expiry', 'session-expiry', 'start redeem logout'),
    run(valid, 'success', 'success', 'start redeem redeem redeem logout'),
    ...['drop', 'busy', 'hang', 'long-interval'].map(name =>
      run(valid, name, 'success', 'start redeem redeem logout')),
    ...['item-refresh', 'item-revoke', 'item-busy'].map(name =>
      run(valid, name, name, 'start redeem session logout')),
    ...['drop', 'busy', 'limit', '401', 'other', 'longer'].map(reason =>
      run(valid, 'session-' + reason, 'session-expiry', 'start redeem session logout')),
  ]);
} finally {
  await rm(tmp, { recursive: true, force: true });
}
