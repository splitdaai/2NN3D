import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { once } from 'node:events';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { request } from 'node:https';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { afterEach, beforeEach, test } from 'node:test';
import { privateKeyToAccount } from 'viem/accounts';
import { parseSiweMessage } from 'viem/siwe';
import { createAuthServer } from './server.mjs';
import { createService } from './service.mjs';

const site = new URL('https://game.example');
const game = {
  id: 'orbit', name: 'Orbit', chainId: 6281971, webPath: '/orbit.html', pairPath: '/pair',
};
const wallet = privateKeyToAccount('0x' + '11'.repeat(32));
const other = privateKeyToAccount('0x' + '22'.repeat(32));
const account = { address: wallet.address, chainId: 6281971 };
const start = '/auth/desktop/start';
const redeem = '/auth/desktop/redeem';

function disposableTLS() {
  const dir = mkdtempSync(join(tmpdir(), 'dogeos-'));
  try {
    execFileSync('openssl', [
      'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes',
      '-subj', '/CN=game.example', '-addext', 'subjectAltName=DNS:game.example', '-days', '1',
      '-keyout', 'key.pem', '-out', 'cert.pem',
    ], { cwd: dir, stdio: 'ignore' });
    return { key: readFileSync(join(dir, 'key.pem')), cert: readFileSync(join(dir, 'cert.pem')) };
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

const tls = disposableTLS();
let server, now;
async function close() {
  if (!server?.listening) return;
  server.close();
  await once(server, 'close');
}

async function listen(options = {}) {
  await close();
  server = createAuthServer({ game, origin: site.origin, ...tls, clock: () => now, ...options });
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
}

beforeEach(async () => {
  now = Date.UTC(2026, 0, 1);
  await listen();
});
afterEach(close);

async function post(path, options = {}) {
  const { body = {}, cookie, token, headers, status = 200, raw, method = 'POST' } = options;
  const native = path.startsWith('/auth/desktop/') || path === '/auth/match/redeem';
  const req = request({
    hostname: '127.0.0.1', port: server.address().port, servername: site.hostname,
    method, path, ca: tls.cert, agent: false,
    headers: {
      Host: site.host, 'Content-Type': 'application/json',
      ...(!native && { Origin: site.origin }), ...(cookie && { Cookie: cookie }),
      ...(token && { Authorization: 'Bearer ' + token }), ...headers,
    },
  });
  if (Array.isArray(raw)) {
    for (const chunk of raw) req.write(chunk);
    req.end();
  } else {
    req.end(raw ?? JSON.stringify(body));
  }
  const [res] = await once(req, 'response');
  let text = '';
  for await (const chunk of res) text += chunk;
  const data = JSON.parse(text);
  const expected = Array.isArray(status) ? status : [status];
  assert.ok(expected.includes(res.statusCode), path + ' returned ' + res.statusCode);
  assert.equal(res.headers['cache-control'], 'no-store');
  assert.equal(res.headers.location, undefined);
  assert.equal(res.headers['access-control-allow-origin'], undefined);
  const issued = res.headers['set-cookie']?.[0];
  if (issued) {
    assert.ok(!native && issued.startsWith('__Host-'));
    assert.ok(issued.endsWith('; Secure; HttpOnly; SameSite=Strict; Path=/'));
  }
  if (res.statusCode >= 400) {
    assert.deepEqual(Object.keys(data), ['error']);
    assert.match(data.error, /^[a-z_]+$/);
  }
  return {
    status: res.statusCode, data, cookie: issued?.split(';')[0],
    cleared: issued?.includes('; Max-Age=0;'), retry: Number(res.headers['retry-after']),
  };
}

async function challenge(code, cookie) {
  return post('/auth/challenge', { body: { ...account, code }, cookie });
}

async function proof(attempt, signer = wallet) {
  const { message } = attempt.data;
  return { ...account, message, signature: await signer.signMessage({ message }) };
}

async function login() {
  const attempt = await challenge();
  return post('/auth/verify', { cookie: attempt.cookie, body: await proof(attempt) });
}

async function review(code) {
  const attempt = await challenge(code);
  const { cookie } = attempt;
  const message = parseSiweMessage(attempt.data.message);
  assert.ok(message.statement.includes(code));
  assert.equal(message.uri, site.origin + '/pair');
  const verified = await post('/auth/verify', { cookie, body: await proof(attempt) });
  assert.equal(verified.data.code, code);
  assert.equal(verified.data.address, account.address);
  assert.equal(verified.data.token, undefined);
  assert.equal(verified.data.playerId, undefined);
  return cookie;
}

test('server issues a scoped SIWE message and rotates the browser cookie on sign-in', async () => {
  const attempt = await challenge();
  const message = parseSiweMessage(attempt.data.message);
  assert.equal(message.scheme, 'https');
  assert.equal(message.domain, site.host);
  assert.equal(message.uri, site.origin + '/orbit.html');
  assert.equal(message.statement, 'Sign in to Orbit in this browser.');
  assert.equal(message.chainId, account.chainId);
  assert.equal(message.address, account.address);
  assert.equal(message.version, '1');
  assert.match(message.nonce, /^[a-f0-9]{48}$/);
  assert.equal(message.issuedAt.getTime(), now);
  assert.equal(message.expirationTime.getTime(), now + 120_000);
  assert.equal(attempt.data.expiresInMs, 120_000);
  const body = await proof(attempt);
  await post('/auth/verify', {
    cookie: attempt.cookie, body, headers: { Origin: 'https://other.example' }, status: 403,
  });
  const otherBrowser = await challenge();
  await post('/auth/verify', { cookie: otherBrowser.cookie, body, status: 401 });
  const signed = await post('/auth/verify', { cookie: attempt.cookie, body });
  assert.ok(signed.cookie && signed.cookie !== attempt.cookie);
  assert.match(signed.data.playerId, /^[a-zA-Z0-9_-]{1,64}$/);
  assert.equal(signed.data.token, undefined);
  assert.equal(signed.data.expiresAt, now + 3_600_000);
  assert.equal(signed.data.expiresInMs, 3_600_000);
  const identity = 'orbit:' + account.address.toLowerCase();
  assert.equal(signed.data.playerId, createHash('sha256').update(identity).digest('base64url'));
  await post('/auth/verify', { cookie: attempt.cookie, body, status: 401 });
  now += 30_000;
  const check = await post('/auth/session', { cookie: signed.cookie, body: account });
  assert.deepEqual(check.data, { ...signed.data, expiresInMs: 3_570_000 });
  const logout = await post('/auth/logout', { cookie: signed.cookie });
  assert.ok(logout.cleared);
  await post('/auth/session', { cookie: signed.cookie, body: account, status: 401 });
  assert.equal((await login()).data.playerId, signed.data.playerId);
});

test('wrong signer, changed message, wrong account or chain never grants a session', async () => {
  for (const change of [
    { address: other.address }, { chainId: 1 }, { signature: '0x' + '00'.repeat(65) },
    { signature: 'bad' }, { message: 'invalid' },
  ]) {
    const attempt = await challenge();
    const body = { ...await proof(attempt), ...change };
    await post('/auth/verify', { cookie: attempt.cookie, body, status: 401 });
    await post('/auth/verify', { cookie: attempt.cookie, body: await proof(attempt), status: 401 });
  }
  const attempt = await challenge();
  await post('/auth/verify', { cookie: attempt.cookie, body: await proof(attempt, other), status: 401 });
  const altered = await challenge();
  const message = altered.data.message.replace('/orbit.html', '/pair');
  const signature = await wallet.signMessage({ message });
  await post('/auth/verify', {
    cookie: altered.cookie, body: { ...account, message, signature }, status: 401,
  });
});

test('account changes, new challenges, expiry and logout invalidate old credentials', async () => {
  const a = await login();
  await post('/auth/session', {
    cookie: a.cookie, body: { ...account, address: other.address }, status: 401,
  });
  await post('/auth/session', { cookie: a.cookie, body: account, status: 401 });
  const b = await login();
  const attempt = await challenge(undefined, b.cookie);
  await post('/auth/session', { cookie: b.cookie, body: account, status: 401 });
  const body = await proof(attempt);
  now = attempt.data.expiresAt;
  await post('/auth/verify', { cookie: attempt.cookie, body, status: 401 });
  const c = await login();
  now = c.data.expiresAt;
  await post('/auth/session', { cookie: c.cookie, body: account, status: 401 });
  const cancelled = await challenge();
  await post('/auth/logout', { cookie: cancelled.cookie });
  await post('/auth/verify', { cookie: cancelled.cookie, body: await proof(cancelled), status: 401 });
});

// Start both operations in the same turn so the second runs at the crypto await point.
test('one verification wins, and cancellation or expiry during verification wins over proof', async () => {
  const { dispatch } = createService(site, game, () => now);
  for (const race of ['verify', 'cancel', 'expire']) {
    const attempt = dispatch('/auth/challenge', null, account);
    const body = await proof(attempt);
    const first = dispatch('/auth/verify', attempt.cookie, body);
    if (race === 'verify') {
      const second = dispatch('/auth/verify', attempt.cookie, body);
      const results = await Promise.allSettled([first, second]);
      assert.equal(results.filter(r => r.status === 'fulfilled').length, 1);
      assert.equal(results.find(r => r.status === 'rejected').reason.status, 401);
    } else {
      if (race === 'cancel') dispatch('/auth/logout', attempt.cookie, {});
      else now = attempt.data.expiresAt;
      await assert.rejects(first, { status: 401 });
    }
  }
});

test('a matching browser approves the desktop, and only one redemption succeeds', async () => {
  const { code, deviceCode: token, interval, expiresInMs } = (await post(start)).data;
  assert.equal(expiresInMs, 300_000);
  const typo = (code.startsWith('A') ? 'B' : 'A') + code.slice(1);
  await post('/auth/challenge', { body: { ...account, code: typo }, status: 410 });
  assert.match(code, /^[A-Z2-9]{5}-[A-Z2-9]{5}$/);
  assert.match(token, /^[\w-]{43}$/);
  const cookie = await review(code);
  const body = { code, ...account };
  await post('/auth/session', { cookie, body: account, status: 401 });
  await post('/auth/approve', { body, status: 401 });
  await post('/auth/approve', { cookie, body: { ...body, code: 'OTHER' }, status: 410 });
  const early = await post(redeem, { token, status: 429 });
  assert.equal(early.retry, interval);
  now += interval * 1000;
  const pending = await post(redeem, { token, status: 202 });
  assert.deepEqual(pending.data, { status: 'pending' });
  assert.equal(pending.retry, interval);
  assert.equal((await post(redeem, { token, status: 429 })).retry, interval);
  await post('/auth/approve', { cookie, body });
  await post('/auth/approve', { cookie, body, status: 401 });
  await post(redeem, { token: code, status: 401 });
  await post(redeem, { token: 'A'.repeat(43), status: 410 });
  now += interval * 1000;

  // Accept either arrival order, without retrying an assertion failure.
  const attempts = await Promise.all([
    post(redeem, { token, status: [200, 410] }),
    post(redeem, { token, status: [200, 410] }),
  ]);
  assert.deepEqual(attempts.map(r => r.status).sort(), [200, 410]);
  const session = attempts.find(r => r.status === 200).data;
  assert.ok(session.token && session.token !== token);
  assert.equal(session.expiresInMs, 3_600_000);
  await post(redeem, { token, status: 410 });
  const web = await login();
  assert.equal(session.playerId, web.data.playerId);
  const live = await post('/auth/desktop/session', { token: session.token });
  assert.equal(live.data.playerId, web.data.playerId);
  assert.equal(live.data.expiresInMs, session.expiresInMs);
  assert.equal(live.data.token, undefined);
  await post('/auth/desktop/session', { token: web.cookie.split('=')[1], status: 401 });
  await post('/auth/desktop/logout', { token: web.cookie.split('=')[1], status: 401 });
  await post('/auth/logout', { cookie: '__Host-orbit=' + session.token, status: 401 });
  await post('/auth/desktop/logout', { token: session.token });
  await post('/auth/desktop/session', { token: session.token, status: 401 });
  await post('/auth/session', { cookie: web.cookie, body: account });
});

test('a display code cannot be claimed twice, approved before proof or used after denial', async () => {
  const { code, deviceCode: token } = (await post(start)).data;
  await post('/auth/challenge', { body: { ...account, code: 'wrong' }, status: 410 });
  const attempt = await challenge(code);
  assert.ok(!attempt.data.message.includes(token));
  await post('/auth/challenge', { body: { ...account, code }, status: 410 });
  await post('/auth/approve', { cookie: attempt.cookie, body: { code, ...account }, status: 401 });
  await post('/auth/deny', { cookie: attempt.cookie, body: { code } });
  await post('/auth/verify', { cookie: attempt.cookie, body: await proof(attempt), status: 401 });
  now += 5000;
  await post(redeem, { token, status: 403 });
  await post(redeem, { token, status: 410 });
});

test('desktop cancellation, changed approval account and pairing expiry invalidate grants', async () => {
  for (const action of ['cancel', 'switch', 'expire']) {
    const { code, deviceCode: token, expiresAt } = (await post(start)).data;
    const cookie = await review(code);
    const body = { ...account, code };
    if (action === 'cancel') {
      await post('/auth/desktop/cancel', { token });
      await post('/auth/approve', { cookie, body, status: 401 });
    } else if (action === 'switch') {
      await post('/auth/approve', { cookie, body: { ...body, address: other.address }, status: 401 });
    } else {
      await post('/auth/approve', { cookie, body });
      now = expiresAt;
    }
    if (action !== 'expire') now += 5000;
    await post(redeem, { token, status: action === 'switch' ? 403 : 410 });
  }
});

test('only the configured HTTPS origin can use cookies and only native clients can poll', async () => {
  assert.throws(() => createAuthServer({ ...tls, game, origin: 'http://game.example' }), /HTTPS/);
  assert.throws(() => createAuthServer({ ...tls, game, origin: 'https://game.example/path' }), /HTTPS/);
  const path = '/auth/challenge';
  for (const headers of [{ Origin: 'https://other.example' }, { Host: 'other.example' }]) {
    await post(path, { body: account, headers, status: 403 });
  }
  await post(start, { headers: { Origin: site.origin }, status: 403 });
  await post(start, { cookie: 'example=1', status: 403 });
  await post(start, { headers: { 'Sec-Fetch-Site': 'same-origin' }, status: 403 });
  await post(path, { body: account, token: 'A'.repeat(43), status: 403 });
  const { cookie } = await challenge();
  await post(path, { body: account, cookie: cookie + '; ' + cookie, status: 400 });
  await post(path, { method: 'PUT', body: account, status: 405 });
  await post(path, { body: { ...account, chainId: 1 }, status: 400 });
  await post(path, { body: { ...account, address: '0x' + '00'.repeat(20) }, status: 400 });
  await post(path, { headers: { 'Content-Type': 'text/plain' }, status: 415 });
  await post(path + '?key=example', { body: account, status: 404 });
  await post(path, { raw: '{', status: 400 });
  await post(path, { raw: 'x'.repeat(4097), status: 413 });
  await post(path, { raw: [' '.repeat(4095), '{}'], status: 413 });
});

test('pairing guesses count against an address budget even when forwarded IPs vary', async () => {
  for (let n = 0; n < 10; ++n) {
    await post('/auth/challenge', {
      body: { ...account, code: 'wrong' }, headers: { 'X-Forwarded-For': '192.0.2.' + n }, status: 410,
    });
  }
  assert.equal((await post(start, { status: 429 })).retry, 60);
  now += 60_000;
  await post(start);
});

test('challenge timeout closes the pairing as expired, even during browser review', async () => {
  for (const verified of [false, true]) {
    const { code, deviceCode: token } = (await post(start)).data;
    const attempt = await challenge(code);
    const { cookie } = attempt;
    if (verified) await post('/auth/verify', { cookie, body: await proof(attempt) });
    now = attempt.data.expiresAt;
    await post(redeem, { token, status: 410 });
    await post('/auth/approve', { cookie, body: { ...account, code }, status: 401 });
  }
});

test('a desktop can cancel after approval and a redeemed session expires on the server', async () => {
  for (const cancel of [true, false]) {
    const { code, deviceCode: token } = (await post(start)).data;
    const cookie = await review(code);
    await post('/auth/approve', { cookie, body: { ...account, code } });
    if (cancel) await post('/auth/desktop/cancel', { token });
    now += 5000;
    const result = await post(redeem, { token, status: cancel ? 410 : 200 });
    if (!cancel) {
      now = result.data.expiresAt;
      await post('/auth/desktop/session', { token: result.data.token, status: 401 });
    }
  }
});

test('game settings scope cookies, signed text, paths, chains and player IDs', async () => {
  const first = await login();
  assert.ok(first.cookie.startsWith('__Host-orbit='));
  const second = {
    id: 'lunar', name: 'Lunar Race', chainId: 1, webPath: '/play', pairPath: '/join',
  };
  await listen({ game: second });
  const body = { ...account, chainId: second.chainId };
  await post('/auth/challenge', { body: account, status: 400 });
  const attempt = await post('/auth/challenge', { body });
  const message = parseSiweMessage(attempt.data.message);
  assert.equal(message.chainId, second.chainId);
  assert.equal(message.statement, 'Sign in to Lunar Race in this browser.');
  assert.equal(message.uri, site.origin + '/play');
  const signed = await post('/auth/verify', {
    cookie: attempt.cookie, body: { ...await proof(attempt), ...body },
  });
  assert.ok(signed.cookie.startsWith('__Host-lunar='));
  assert.notEqual(signed.data.playerId, first.data.playerId);
  const { code } = (await post(start)).data;
  const pair = await post('/auth/challenge', { body: { ...body, code } });
  const desktop = parseSiweMessage(pair.data.message);
  assert.equal(desktop.uri, site.origin + '/join');
  assert.ok(desktop.statement.includes('Lunar Race') && desktop.statement.includes(code));
});

test('bad game settings and incomplete proxy settings stop startup', () => {
  const config = { game, ...tls, origin: site.origin };
  for (const change of [
    { id: 'bad; cookie' }, { name: 'Game\nURI: bad' }, { chainId: 2 ** 32 },
    { webPath: '//other.example' }, { pairPath: '/a/../b' }, { pairPath: game.webPath },
  ]) {
    assert.throws(() => createAuthServer({ ...config, game: { ...game, ...change } }), /Invalid game/);
  }
  for (const trustedProxy of [{ address: '127.0.0.1' }, { address: '*', header: 'X-Real-IP' }]) {
    assert.throws(() => createAuthServer({ ...config, trustedProxy }), /AUTH_TRUSTED_PROXY/);
  }
});

test('cancel removes the display code, and challenge lifetime is bounded by the pairing', async () => {
  const cancelled = (await post(start)).data;
  await post('/auth/desktop/cancel', { token: cancelled.deviceCode });
  await post('/auth/challenge', { body: { ...account, code: cancelled.code }, status: 410 });
  const pair = (await post(start)).data;
  assert.equal(pair.expiresAt, now + 300_000);
  now += 240_000;
  const attempt = await challenge(pair.code);
  assert.equal(attempt.data.expiresAt, pair.expiresAt);
  assert.equal(attempt.data.expiresInMs, 60_000);
  now += 15_000;
  const verified = await post('/auth/verify', { cookie: attempt.cookie, body: await proof(attempt) });
  assert.equal(verified.data.expiresInMs, 45_000);
  now = pair.expiresAt;
  await post(redeem, { token: pair.deviceCode, status: 410 });
});

test('an invalid proof, logout or a replacement challenge denies a claimed pairing', async () => {
  for (const action of ['invalid', 'logout', 'replace']) {
    const { code, deviceCode: token } = (await post(start)).data;
    const attempt = await challenge(code);
    const { cookie } = attempt;
    if (action === 'invalid') {
      const result = await post('/auth/verify', {
        cookie, body: await proof(attempt, other), status: 401,
      });
      assert.equal(result.data.error, 'invalid_proof');
    } else if (action === 'logout') {
      await post('/auth/logout', { cookie });
    } else {
      await challenge(undefined, cookie);
    }
    now += 5000;
    assert.equal((await post(redeem, { token, status: 403 })).data.error, 'denied');
  }
});

test('malformed session and approval accounts revoke the credential', async () => {
  const signed = await login();
  const check = await post('/auth/session', { cookie: signed.cookie, status: 401 });
  assert.equal(check.data.error, 'account_changed');
  await post('/auth/session', { cookie: signed.cookie, body: account, status: 401 });
  const { code, deviceCode: token } = (await post(start)).data;
  const cookie = await review(code);
  const body = { ...account, code, chainId: '0x5fdaf3' };
  const failed = await post('/auth/approve', { cookie, body, status: 401 });
  assert.equal(failed.data.error, 'account_changed');
  now += 5000;
  assert.equal((await post(redeem, { token, status: 403 })).data.error, 'denied');
});

test('a trusted proxy supplies one IP per client and cannot supply lists or empty values', async () => {
  const trustedProxy = { address: '127.0.0.1', header: 'X-Game-IP' };
  await listen({ trustedProxy });
  for (const headers of [{}, { 'X-Game-IP': '192.0.2.1, 192.0.2.2' },
                         { 'X-Game-IP': ['192.0.2.1', '192.0.2.2'] }]) {
    const error = await post(start, { headers, status: 400 });
    assert.equal(error.data.error, 'invalid_client_ip');
  }
  const alice = { 'X-Game-IP': '2001:db8::1' };
  const bob = { 'X-Game-IP': '192.0.2.2' };
  for (let i = 0; i < 10; ++i) {
    await post('/auth/challenge', { headers: alice, body: { ...account, code: 'wrong' }, status: 410 });
  }
  await post(start, { headers: { 'X-Game-IP': '2001:0db8:0::1' }, status: 429 });
  await post(start, { headers: bob });
  await post('/auth/challenge', { headers: bob, body: account });
});

test('a peer outside the proxy setting cannot choose the address charged', async () => {
  await listen({ trustedProxy: { address: '192.0.2.1', header: 'X-Game-IP' } });
  for (let i = 0; i < 10; ++i) {
    await post(start, { headers: { 'X-Game-IP': '192.0.2.' + i } });
  }
  await post(start, { headers: { 'X-Game-IP': '192.0.2.11' }, status: 429 });
});

test('60 session calls fill a window, invalid origins do not, and the next window resets', async () => {
  await post('/auth/session', { headers: { Origin: 'https://other.example' }, status: 403 });
  for (let i = 0; i < 60; ++i) await post('/auth/session', { status: 401 });
  assert.equal((await post('/auth/session', { status: 429 })).retry, 60);
  now += 60_000;
  await post('/auth/session', { status: 401 });
});

test('eight desktops can poll on schedule and a browser can still claim a code', async () => {
  const pairs = [];
  for (let i = 0; i < 8; ++i) pairs.push((await post(start)).data);
  for (let tick = 0; tick < 11; ++tick) {
    now += 5000;
    await Promise.all(pairs.map(pair => post(redeem, { token: pair.deviceCode, status: 202 })));
  }
  await challenge(pairs[0].code);
});

test('other traffic cannot block logout, denial, cancellation or a known pairing poll', async () => {
  const web = await login();
  const pair = (await post(start)).data;
  const reviewCookie = await review(pair.code);
  await post('/auth/approve', { cookie: reviewCookie, body: { ...account, code: pair.code } });
  now += 5000;
  const desktop = (await post(redeem, { token: pair.deviceCode })).data;
  const denied = (await post(start)).data;
  const { cookie } = await challenge(denied.code);
  const cancelled = (await post(start)).data;
  for (let i = 0; i < 60; ++i) await post('/auth/session', { status: [401, 429] });
  await post('/auth/session', { status: 429 });
  await post(redeem, { token: 'a'.repeat(43), status: 429 });
  await post('/auth/logout', { cookie: web.cookie });
  await post('/auth/desktop/logout', { token: desktop.token });
  await post('/auth/deny', { cookie, body: { code: denied.code } });
  await post('/auth/desktop/cancel', { token: cancelled.deviceCode });
  now += 5000;
  await post(redeem, { token: denied.deviceCode, status: 403 });
  now += 60_000;
  await post('/auth/session', { cookie: web.cookie, body: account, status: 401 });
  await post('/auth/desktop/session', { token: desktop.token, status: 401 });
  await post(redeem, { token: cancelled.deviceCode, status: 410 });
});

test('a live session skips the address budget only to log out', async () => {
  const { cookie } = await login();
  const guess = { cookie, body: { ...account, code: 'wrong' } };
  for (let i = 0; i < 9; ++i) await post('/auth/challenge', { ...guess, status: 410 });
  await post('/auth/challenge', { ...guess, status: 429 });
  for (let i = 0; i < 48; ++i) await post('/auth/session', { cookie, body: account });
  await post('/auth/session', { cookie, body: account, status: 429 });
  await post('/auth/deny', { ...guess, status: 429 });
  assert.ok((await post('/auth/logout', { cookie })).cleared);
});

test('internal exceptions are never returned as error text', async () => {
  await listen({ clock() { throw new Error('private diagnostic'); } });
  const result = await post(start, { status: 500 });
  assert.deepEqual(result.data, { error: 'internal_error' });
});

test('browser and desktop credentials stay out of logs, including on error paths', async t => {
  let writes = 0;
  const record = () => { writes++; return true; };
  for (const method of ['log', 'info', 'debug', 'warn', 'error']) {
    t.mock.method(console, method, record);
  }
  t.mock.method(process.stderr, 'write', record);
  const web = await login();
  await post('/auth/verify', { cookie: web.cookie, status: 401 });
  const { code, deviceCode: token } = (await post(start)).data;
  const cookie = await review(code);
  await post('/auth/approve', { cookie, body: { ...account, code } });
  await post(redeem, { token, status: 429 });
  now += 5000;
  const session = (await post(redeem, { token })).data;
  await post('/auth/desktop/logout', { token: session.token });
  assert.equal(writes, 0);
});

const matchKeys = { ridge: 'a'.repeat(43), valley: 'b'.repeat(43) };
const redemption = '/auth/match/redeem';

test('match configuration rejects short keys, invalid names and shared credentials', () => {
  for (const keys of [{ ridge: 'short' }, { 'bad/name': matchKeys.ridge },
                      { ridge: matchKeys.ridge, valley: matchKeys.ridge }]) {
    assert.throws(() => createService(site, game, Date.now, keys), /match/);
  }
});

test('only the selected server can redeem a web pass and concurrent redemption wins once', async () => {
  await listen({ matchKeys });
  const { cookie, data: { playerId } } = await login();
  const body = { match: 'ridge', playerId };
  await post('/auth/pass', { body, status: 401 });
  await post('/auth/pass', { cookie, body: { ...body, playerId: 'someone' }, status: 401 });
  await post('/auth/pass', { cookie, body: { ...body, match: 'other' }, status: 404 });
  const { data } = await post('/auth/pass', { cookie, body });
  assert.equal(data.expiresInMs, 30_000);
  assert.match(data.pass, /^[\w-]{43}$/);
  const join = { token: matchKeys.ridge, body: { match: 'ridge', pass: data.pass } };
  await post(redemption, { body: join.body, status: 401 });
  await post(redemption, { ...join, headers: { Origin: site.origin }, status: 403 });
  await post(redemption, { ...join, cookie, status: 403 });
  await post(redemption, { ...join, token: matchKeys.valley, status: 401 });
  await post(redemption, {
    token: matchKeys.valley, body: { match: 'valley', pass: data.pass }, status: 410,
  });
  const results = await Promise.all([1, 2].map(() => post(redemption, { ...join, status: [200, 410] })));
  assert.deepEqual(results.map(r => r.status).sort(), [200, 410]);
  assert.deepEqual(results.find(r => r.status === 200).data, { playerId });
  await post(redemption, { ...join, status: 410 });
});

test('server redemption stays available when player address budgets fill', async () => {
  await listen({ matchKeys });
  const { cookie, data: { playerId } } = await login();
  const match = 'ridge';
  const { data: { pass } } = await post('/auth/pass', { cookie, body: { match, playerId } });
  const server = { token: matchKeys.ridge, body: { match, pass: 'z'.repeat(43) } };
  for (let i = 0; i < 65; ++i) await post(redemption, { ...server, status: 410 });
  const joined = await post(redemption, { ...server, body: { match, pass } });
  assert.deepEqual(joined.data, { playerId });
  // The exemption is specific to the redemption route and still checks the named match.
  await post(redemption, { ...server, token: matchKeys.valley, status: 401 });
  await post('/auth/desktop/session', { token: matchKeys.ridge, status: 401 });
});

test('unknown and missing server keys use the address budget, known keys do not', async () => {
  await listen({ matchKeys });
  const body = { match: 'ridge', pass: 'z'.repeat(43) };
  const token = 'w'.repeat(43);
  for (let i = 0; i < 60; ++i) await post(redemption, { body, token, status: 401 });
  await post(redemption, { body, token, status: 429 });
  await post(redemption, { body, status: 429 });
  await post('/auth/desktop/session', { token: matchKeys.ridge, status: 429 });
  await post(redemption, { body, token: matchKeys.ridge, status: 410 });
  await post(redemption, { body, token: matchKeys.valley, status: 401 });
});

test('a pass cannot outlive the session that issued it', async () => {
  await listen({ matchKeys });
  const { cookie, data: { playerId, expiresAt } } = await login();
  now = expiresAt - 1000;
  const match = 'ridge';
  const { data } = await post('/auth/pass', { cookie, body: { match, playerId } });
  assert.equal(data.expiresAt, expiresAt);
  assert.equal(data.expiresInMs, 1000);
  now = expiresAt;
  await post(redemption, {
    token: matchKeys.ridge, body: { match, pass: data.pass }, status: 410,
  });
});

test('replacement, expiry and logout invalidate outstanding passes', async () => {
  await listen({ matchKeys });
  const { cookie, data: { playerId } } = await login();
  const issue = async () => (await post('/auth/pass', { cookie, body: { match: 'ridge', playerId } })).data;
  const refused = pass => post(redemption, {
    token: matchKeys.ridge, body: { match: 'ridge', pass }, status: 410,
  });
  const first = await issue();
  const second = await issue();
  await refused(first.pass);
  now += second.expiresInMs;
  await refused(second.pass);
  const last = await issue();
  await post('/auth/logout', { cookie });
  await refused(last.pass);
});

test('desktop credentials issue a pass only after approval and private redemption', async () => {
  await listen({ matchKeys });
  const { data: { deviceCode, code, interval } } = await post(start);
  const cookie = await review(code);
  await post('/auth/pass', { cookie, body: { match: 'ridge' }, status: 401 });
  await post('/auth/desktop/pass', { token: deviceCode, status: 401 });
  await post('/auth/approve', { cookie, body: { ...account, code } });
  now += interval * 1000;
  const { data: { token, playerId } } = await post(redeem, { token: deviceCode });
  const body = { match: 'ridge', playerId };
  const { data: { pass } } = await post('/auth/desktop/pass', { token, body });
  const joined = await post(redemption, { token: matchKeys.ridge, body: { match: 'ridge', pass } });
  assert.deepEqual(joined.data, { playerId });
  const fresh = await post('/auth/desktop/pass', { token, body });
  await post('/auth/desktop/logout', { token });
  await post(redemption, {
    token: matchKeys.ridge, body: { match: 'ridge', pass: fresh.data.pass }, status: 410,
  });
});
