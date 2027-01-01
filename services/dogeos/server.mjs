import { readFileSync } from 'node:fs';
import { createServer } from 'node:https';
import { createService, Failure } from './service.mjs';
import { createLimiter } from './limits.mjs';

const MAX_BYTES = 4096;

function credential(req, site, cookieName) {
  const headers = req.headers;
  if (headers.host !== site.host) throw new Failure(403, 'wrong_host');
  if (req.url.startsWith('/auth/desktop/') || req.url === '/auth/match/redeem') {
    if (headers.origin !== undefined || headers.cookie !== undefined ||
        headers['sec-fetch-site'] !== undefined) throw new Failure(403, 'native_only');
    if (req.url === '/auth/desktop/start') return null;
    const match = /^Bearer ([\w-]{43})$/.exec(headers.authorization ?? '');
    // Charge absent or malformed server credentials to the address before rejecting them.
    if (!match && req.url === '/auth/match/redeem') return null;
    if (!match) throw new Failure(401, 'unauthorized');
    return match[1];
  }

  if (headers.origin !== site.origin || headers.authorization !== undefined) {
    throw new Failure(403, 'wrong_origin');
  }
  const prefix = cookieName + '=';
  const cookies = (headers.cookie ?? '').split(';').map(s => s.trim())
    .filter(s => s.startsWith(prefix));
  if (!cookies.length) return null;
  const token = cookies[0].slice(prefix.length);
  if (cookies.length !== 1 || !/^[\w-]{43}$/.test(token)) throw new Failure(400, 'bad_cookie');
  return token;
}

async function readBody(req) {
  if (!/^application\/json(?:;\s*charset=utf-8)?$/i.test(req.headers['content-type'] ?? '') ||
      req.headers['content-encoding']) throw new Failure(415, 'json_required');
  if (Number(req.headers['content-length']) > MAX_BYTES) throw new Failure(413, 'too_large');
  const chunks = [];
  let size = 0;
  for await (const chunk of req.iterator({ destroyOnReturn: false })) {
    size += chunk.length;
    if (size > MAX_BYTES) throw new Failure(413, 'too_large');
    chunks.push(chunk);
  }
  try {
    const value = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks)));
    if (value && typeof value === 'object' && !Array.isArray(value)) return value;
  } catch {
    // Discard parser diagnostics, which may contain credentials.
  }
  throw new Failure(400, 'bad_json');
}

function send(res, cookieName, { status = 200, data, cookie, retryAfter }) {
  if (cookie !== undefined) {
    const value = cookie ?? '; Max-Age=0';
    res.setHeader('Set-Cookie', `${cookieName}=${value}; Secure; HttpOnly; SameSite=Strict; Path=/`);
  }
  if (retryAfter) res.setHeader('Retry-After', String(retryAfter));
  res.writeHead(status, {
    'Content-Type': 'application/json',
    'Cache-Control': 'no-store',
    'X-Content-Type-Options': 'nosniff',
    'Referrer-Policy': 'no-referrer',
  });
  res.end(JSON.stringify(data));
}

export function createAuthServer({ game, origin, key, cert, trustedProxy, clock = Date.now,
                                   matchKeys, shop }) {
  const site = new URL(origin);
  if (site.protocol !== 'https:' || origin !== site.origin) {
    throw new Error('AUTH_ORIGIN must be a canonical HTTPS origin without a trailing slash');
  }
  const { dispatch, exemptFromAddressLimit } = createService(site, game, clock, matchKeys, shop);
  const cookieName = '__Host-' + game.id;
  const limit = createLimiter(clock, trustedProxy);
  const tls = { key, cert, minVersion: 'TLSv1.2', requestTimeout: 15_000, headersTimeout: 10_000 };
  return createServer(tls, async (req, res) => {
    try {
      if (req.method !== 'POST') throw new Failure(405, 'post_required');
      if (!/^\/auth\/[a-z/]+$/.test(req.url)) throw new Failure(404, 'not_found');
      const token = credential(req, site, cookieName);
      if (!exemptFromAddressLimit(req.url, token)) limit(req);
      if (req.url === '/auth/match/redeem' && !token) throw new Failure(401, 'unauthorized');
      const body = await readBody(req);
      const result = await dispatch(req.url, token, body);
      // Client clocks can disagree with ours. Include only the time still available
      // after verification, including any shorter deadline inherited from a pairing.
      if (result.data.expiresAt !== undefined) {
        result.data.expiresInMs = Math.max(0, result.data.expiresAt - clock());
      }
      send(res, cookieName, result);
    } catch (error) {
      if (res.headersSent || res.destroyed) return res.destroy();
      if (!req.complete) res.setHeader('Connection', 'close');
      const failure = error instanceof Failure ? error : new Failure(500, 'internal_error');
      send(res, cookieName, {
        status: failure.status, data: { error: failure.message }, retryAfter: failure.retryAfter,
      });
    }
  });
}

function required(name) {
  const value = process.env[name];
  if (!value) throw new Error('Missing ' + name);
  return value;
}

if (import.meta.main) {
  const { AUTH_TRUSTED_PROXY, AUTH_CLIENT_IP_HEADER, AUTH_PORT = '8443' } = process.env;
  const config = process.argv[2];
  if (!config) throw new Error('Usage: node server.mjs path/to/game.json');
  const game = JSON.parse(readFileSync(config, 'utf8'));
  let shop;
  if (process.env.AUTH_SHOP_CONFIG) {
    const { createShop } = await import('./shop.mjs');
    const database = required('AUTH_SHOP_DATABASE');
    if (database === ':memory:') throw new Error('Use a persistent shop database');
    shop = createShop({
      game, database, policy: JSON.parse(readFileSync(process.env.AUTH_SHOP_CONFIG, 'utf8')),
    });
  }
  const server = createAuthServer({
    game, shop,
    origin: required('AUTH_ORIGIN'),
    key: readFileSync(required('AUTH_KEY')),
    cert: readFileSync(required('AUTH_CERT')),
    matchKeys: process.env.AUTH_MATCH_KEYS ? parseMatchKeys(process.env.AUTH_MATCH_KEYS) : {},
    trustedProxy: AUTH_TRUSTED_PROXY !== undefined || AUTH_CLIENT_IP_HEADER !== undefined
      ? { address: AUTH_TRUSTED_PROXY, header: AUTH_CLIENT_IP_HEADER }
      : undefined,
  });
  server.listen(Number(AUTH_PORT), '127.0.0.1');
}

function parseMatchKeys(value) {
  try {
    return JSON.parse(value);
  } catch {
    throw new Error('Invalid AUTH_MATCH_KEYS JSON');
  }
}
