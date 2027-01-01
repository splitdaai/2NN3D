import { createHash, randomBytes, randomInt, timingSafeEqual } from 'node:crypto';
import { createWallet } from './wallet.mjs';

const MINUTE = 60_000;
const CHALLENGE = 2 * MINUTE;
const PAIRING = 5 * MINUTE;
const SESSION = 60 * MINUTE;
const PASS_MS = 30_000;
const INTERVAL = 5; // Seconds between polls.
const CAPACITY = 4096;
const ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';

export class Failure extends Error {
  constructor(status, reason, retryAfter) {
    super(reason);
    this.status = status;
    this.retryAfter = retryAfter;
  }
}

function secret() {
  return randomBytes(32).toString('base64url');
}

function key(token) {
  return createHash('sha256').update(token).digest('hex');
}

function authenticates(token, expected) {
  return expected !== undefined && typeof token === 'string' && /^[\w-]{43}$/.test(token) &&
    timingSafeEqual(expected, Buffer.from(token));
}

function displayCode() {
  const group = () => Array.from({ length: 5 }, () => ALPHABET[randomInt(ALPHABET.length)]).join('');
  return group() + '-' + group();
}

function requireMatch(state, type) {
  if (state?.type !== type) throw new Failure(401, 'unauthorized');
}

// One process owns all transitions. Never cross an await between checking and consuming a grant.
export function createService(site, game, clock = Date.now, matchKeys = {}, shop) {
  const { account, challenge, player, provesWallet } = createWallet(site, game);
  if (!matchKeys || typeof matchKeys !== 'object' || Array.isArray(matchKeys))
    throw new Error('Expected a match key map');
  const matches = new Map();
  const servers = new Map(); // Check server credentials before reading the match from the body.
  for (const [match, value] of Object.entries(matchKeys)) {
    if (!/^[A-Za-z0-9_-]{1,48}$/.test(match) || typeof value !== 'string' ||
        !/^[\w-]{43}$/.test(value)) throw new Error('Invalid match configuration');
    const digest = key(value);
    if (servers.has(digest)) throw new Error('Use a separate key for each match');
    const bytes = Buffer.from(value);
    matches.set(match, bytes);
    servers.set(digest, bytes);
  }
  const passes = new Map(); // One outstanding pass per live session, stored by digest.
  const tickets = new Map(); // Hashed cookie or session token -> challenge, approval or session.
  const devices = new Map(); // Hashed private code -> pairing.
  const displays = new Map(); // Public code -> same pairing, for browser lookup only.

  function removePair(pair) {
    devices.delete(pair.id);
    displays.delete(pair.code);
    tickets.delete(pair.browser);
  }

  function revoke(id) {
    const state = tickets.get(id);
    if (state?.pair) state.pair.status = 'denied';
    if (state?.pass) passes.delete(state.pass);
    tickets.delete(id);
  }

  function sweep(now) {
    for (const [digest, pass] of passes) {
      if (now >= pass.expiresAt) passes.delete(digest);
    }
    for (const pair of devices.values()) {
      if (now >= pair.expiresAt) removePair(pair);
    }
    for (const [id, state] of tickets) {
      if (now < state.expiresAt) continue;
      if (state.pair) removePair(state.pair);
      else revoke(id);
    }
  }

  function start(now) {
    if (devices.size >= CAPACITY) throw new Failure(503, 'busy');
    const deviceCode = secret();
    let code = displayCode();
    while (displays.has(code)) code = displayCode();
    const expiresAt = now + PAIRING;
    const pair = {
      id: key(deviceCode), code, status: 'open', expiresAt, nextPoll: now + INTERVAL * 1000,
    };
    devices.set(pair.id, pair);
    displays.set(code, pair);
    return { data: { deviceCode, code, expiresAt, interval: INTERVAL } };
  }

  function begin(id, body, now) {
    const address = account(body);
    if (!address) throw new Failure(400, 'invalid_account');
    const pair = displays.get(body.code);
    if (Object.hasOwn(body, 'code') && pair?.status !== 'open') {
      throw new Failure(410, 'invalid_pair');
    }
    if (tickets.size >= CAPACITY) throw new Failure(503, 'busy');
    const expiresAt = Math.min(now + CHALLENGE, pair?.expiresAt ?? Infinity);
    const proof = challenge(address, pair?.code, now, expiresAt);
    const cookie = secret();
    const browser = key(cookie);
    revoke(id);
    if (pair) {
      pair.status = 'claimed';
      pair.browser = browser;
    }
    tickets.set(browser, { type: 'challenge', ...proof, pair, expiresAt });
    return { data: { message: proof.message, expiresAt }, cookie };
  }

  function issue(address, type, now) {
    if (tickets.size >= CAPACITY) throw new Failure(503, 'busy');
    const token = secret();
    const expiresAt = now + SESSION;
    tickets.set(key(token), { type, address, expiresAt });
    const data = { ...player(address), expiresAt };
    return type === 'web' ? { data, cookie: token } : { data: { ...data, token } };
  }

  function issuePass(state, type, { match, playerId }, now) {
    requireMatch(state, type);
    if (!matches.has(match)) throw new Failure(404, 'unknown_match');
    const owner = player(state.address).playerId;
    if (playerId !== owner) throw new Failure(401, 'account_changed');
    const pass = secret();
    const expiresAt = Math.min(now + PASS_MS, state.expiresAt);
    if (state.pass) passes.delete(state.pass);
    state.pass = key(pass);
    passes.set(state.pass, { match, playerId: owner, expiresAt });
    return { data: { pass, expiresAt } };
  }

  function redeemPass(token, { match, pass }) {
    if (!authenticates(token, matches.get(match))) throw new Failure(401, 'unauthorized');
    if (typeof pass !== 'string' || !/^[\w-]{43}$/.test(pass)) throw new Failure(410, 'invalid_pass');
    const digest = key(pass);
    const grant = passes.get(digest);
    if (!grant || grant.match !== match) throw new Failure(410, 'invalid_pass');
    passes.delete(digest);
    return { data: { playerId: grant.playerId } };
  }

  async function verify(id, state, body, now) {
    requireMatch(state, 'challenge');
    const valid = await provesWallet(state, body, now);
    // Logout, cancellation, expiry or a second verification may have won while awaiting viem.
    const finished = clock();
    if (tickets.get(id) !== state || finished >= state.expiresAt) {
      throw new Failure(401, 'unauthorized');
    }
    if (!valid) {
      revoke(id);
      throw new Failure(401, 'invalid_proof');
    }
    const { pair, fields: { address }, expiresAt } = state;
    tickets.delete(id);
    if (!pair) {
      const result = issue(address, 'web', finished);
      if (shop) result.data.shopItem = shop.itemId;
      return result;
    }

    // Signing for desktop grants neither a web session nor permission to redeem.
    tickets.set(id, { type: 'review', address, pair, expiresAt });
    return { data: { code: pair.code, address, chainId: state.fields.chainId, expiresAt } };
  }

  function decide(id, state, body, approve) {
    if (approve) requireMatch(state, 'review');
    const pair = state?.pair;
    if (!pair || pair.code !== body.code) throw new Failure(410, 'invalid_pair');
    if (approve && account(body) !== state.address) {
      revoke(id);
      throw new Failure(401, 'account_changed');
    }
    tickets.delete(id);
    if (approve) pair.address = state.address;
    pair.status = approve ? 'approved' : 'denied';
    return { data: { status: pair.status }, cookie: null };
  }

  function redeem(pair, now) {
    if (!pair) throw new Failure(410, 'invalid_pair');
    if (now < pair.nextPoll) {
      throw new Failure(429, 'slow_down', Math.ceil((pair.nextPoll - now) / 1000));
    }
    pair.nextPoll = now + INTERVAL * 1000;
    if (pair.status === 'open' || pair.status === 'claimed') {
      return { status: 202, data: { status: 'pending' }, retryAfter: INTERVAL };
    }
    if (pair.status === 'denied') {
      removePair(pair);
      throw new Failure(403, 'denied');
    }
    if (pair.status !== 'approved') throw new Failure(410, 'invalid_pair');
    const result = issue(pair.address, 'desktop', now);
    removePair(pair);
    return result;
  }

  // Revocation must work even when the address budget is full. Known pairings already
  // have an independent poll interval. Unknown tokens still cost an address attempt.
  function exemptFromAddressLimit(path, token) {
    if (!token) return false;
    const id = key(token);
    // Many players share a server address. Redemption still checks the specific match key.
    if (path === '/auth/match/redeem') return authenticates(token, servers.get(id));
    if (path === '/auth/desktop/redeem' || path === '/auth/desktop/cancel') {
      const pair = devices.get(id);
      return pair !== undefined && clock() < pair.expiresAt;
    }
    const state = tickets.get(id);
    if (!state || clock() >= state.expiresAt) return false;
    if (path === '/auth/logout') return state.type !== 'desktop';
    if (path === '/auth/desktop/logout') return state.type === 'desktop';
    return path === '/auth/deny' && state.pair !== undefined;
  }

  function requireLive(id, state) {
    if (tickets.get(id) !== state || clock() >= state.expiresAt)
      throw new Failure(401, 'unauthorized');
  }

  // Optional item lookup cannot consume the native client's entire five-second timeout.
  async function desktopItem(result, id) {
    const state = tickets.get(id);
    let timer;
    try {
      const timeout = new Promise(resolve => { timer = setTimeout(resolve, 2500); });
      const read = shop.entitlement(state.address, () => requireLive(id, state));
      const item = await Promise.race([read, timeout]);
      if (item) result.data.itemId = item;
    } catch {
      // An unavailable ownership check hides the badge. It cannot invalidate sign-in.
    } finally {
      clearTimeout(timer);
    }
    requireLive(id, state);
    return result;
  }

  function dispatch(path, token, body) {
    const now = clock();
    sweep(now);
    const id = token ? key(token) : null;
    const state = tickets.get(id);
    const pair = devices.get(id);
    if (state?.type === 'desktop' && !path.startsWith('/auth/desktop/')) {
      throw new Failure(401, 'unauthorized');
    }
    switch (path) {
      case '/auth/shop/item':
      case '/auth/shop/order':
      case '/auth/shop/claim':
        if (!shop) throw new Failure(404, 'not_found');
        requireMatch(state, 'web');
        if (account(body) !== state.address) throw new Failure(401, 'account_changed');
        return shop.request(path.slice('/auth/shop/'.length), state.address, body,
                            () => requireLive(id, state));
      case '/auth/pass':
        return issuePass(state, 'web', body, now);
      case '/auth/desktop/pass':
        return issuePass(state, 'desktop', body, now);
      case '/auth/match/redeem':
        return redeemPass(token, body);
      case '/auth/challenge':
        return begin(id, body, now);
      case '/auth/verify':
        return verify(id, state, body, now);
      case '/auth/approve':
      case '/auth/deny':
        return decide(id, state, body, path === '/auth/approve');
      case '/auth/session':
        requireMatch(state, 'web');
        if (account(body) !== state.address) {
          revoke(id);
          throw new Failure(401, 'account_changed');
        }
        return { data: { ...player(state.address), expiresAt: state.expiresAt } };
      case '/auth/logout':
        revoke(id);
        return { data: {}, cookie: null };
      case '/auth/desktop/start':
        return start(now);
      case '/auth/desktop/redeem': {
        const result = redeem(pair, now);
        return shop && result.data.token ? desktopItem(result, key(result.data.token)) : result;
      }
      case '/auth/desktop/cancel':
        if (!pair) throw new Failure(410, 'invalid_pair');
        removePair(pair);
        return { data: {} };
      case '/auth/desktop/session': {
        requireMatch(state, 'desktop');
        const result = { data: { ...player(state.address), expiresAt: state.expiresAt } };
        return shop ? desktopItem(result, id) : result;
      }
      case '/auth/desktop/logout':
        requireMatch(state, 'desktop');
        revoke(id);
        return { data: {} };
      default:
        throw new Failure(404, 'not_found');
    }
  }

  return { dispatch, exemptFromAddressLimit };
}
