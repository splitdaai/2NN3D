import { isIP, SocketAddress } from 'node:net';
import { Failure } from './service.mjs';

const WINDOW = 60_000;
// fe80::/10 in the lower-case form canonicalIP returns.
const LINK_LOCAL = /^fe[89ab][0-9a-f]:/;

// One spelling per address. An IPv4-mapped IPv6 address becomes the IPv4 address it carries.
function canonicalIP(value) {
  if (typeof value !== 'string' || value.includes('%')) return null;
  const family = isIP(value);
  if (family === 4) return value;
  if (family !== 6) return null;
  const { address } = new SocketAddress({ address: value, family: 'ipv6' });
  return /^::ffff:(\d+\.\d+\.\d+\.\d+)$/.exec(address)?.[1] ?? address;
}

// A dual-stack listener reports IPv4 peers as IPv6, and link-local peers carry a zone.
function peerIP(req) {
  return canonicalIP(req.socket.remoteAddress?.split('%')[0]);
}

// One host usually holds a whole IPv6 /64, so all of its addresses share a budget.
function budgetKey(ip) {
  if (isIP(ip) !== 6) return ip;
  const [head, tail = []] = ip.split('::').map(half => half.split(':').filter(Boolean));
  const zeros = Array(8 - head.length - tail.length).fill('0');
  return [...head, ...zeros, ...tail].slice(0, 4).join(':');
}

// A trusted proxy must overwrite this header with one IP. Never interpret a forwarding chain.
function addressReader(proxy) {
  if (!proxy) return peerIP;
  const address = canonicalIP(proxy.address);
  if (!address || typeof proxy.header !== 'string' || !/^[a-z][a-z0-9-]*$/i.test(proxy.header)) {
    throw new Error('Set AUTH_TRUSTED_PROXY to one IP and AUTH_CLIENT_IP_HEADER to its header name');
  }
  // The same link-local address can belong to a different host on each network link.
  if (LINK_LOCAL.test(address)) {
    throw new Error('AUTH_TRUSTED_PROXY cannot be a link-local address');
  }
  const header = proxy.header.toLowerCase();
  return req => {
    const peer = peerIP(req);
    if (peer !== address) return peer;
    const values = req.headersDistinct[header];
    const client = values?.length === 1 && canonicalIP(values[0]);
    if (!client) throw new Failure(400, 'invalid_client_ip');
    return client;
  };
}

export function createLimiter(clock, trustedProxy) {
  const address = addressReader(trustedProxy);
  const clients = new Map();
  return req => {
    const key = budgetKey(address(req));
    const now = clock();
    for (const [peer, entry] of clients) {
      if (entry.until <= now) clients.delete(peer);
    }
    let entry = clients.get(key);
    if (!entry) {
      if (clients.size >= 4096) throw new Failure(503, 'busy');
      entry = { until: now + WINDOW, requests: 0, starts: 0 };
      clients.set(key, entry);
    }
    const starts = req.url === '/auth/challenge' || req.url === '/auth/desktop/start';
    if (++entry.requests > 60 || (starts && ++entry.starts > 10)) {
      throw new Failure(429, 'slow_down', Math.ceil((entry.until - now) / 1000));
    }
  };
}
