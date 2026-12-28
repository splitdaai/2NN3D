import assert from 'node:assert/strict';
import { test } from 'node:test';
import { createLimiter } from './limits.mjs';

const slow = { status: 429, message: 'slow_down' };

// Charge desktop starts, which allow 10 per budget, as seen by a listener or its proxy.
function starts(trustedProxy) {
  const limit = createLimiter(() => 0, trustedProxy);
  return (remoteAddress, client) => limit({
    url: '/auth/desktop/start',
    socket: { remoteAddress },
    headersDistinct: client ? { 'x-real-ip': [client] } : {},
  });
}

test('addresses in one IPv6 /64 share a budget and other networks keep their own', () => {
  const start = starts();
  for (let i = 0; i < 10; ++i) start('2001:db8:0:1::' + i);
  assert.throws(() => start('2001:db8:0:1:ffff:ffff:ffff:ffff'), slow);
  start('2001:db8:0:2::1');
});

test('zeros omitted inside the network prefix do not merge networks', () => {
  const start = starts();
  for (let i = 0; i < 10; ++i) start('1:0:0:3::' + i);
  assert.throws(() => start('1::3:4:5:6:7'), slow);
  start('1::4:4:5:6:7');
  start('::1');
});

test('an IPv4-mapped address shares the budget of its IPv4 address', () => {
  const start = starts();
  for (let i = 0; i < 5; ++i) {
    start('192.0.2.5');
    start('::ffff:192.0.2.5');
  }
  assert.throws(() => start('192.0.2.5'), slow);
  assert.throws(() => start('::ffff:c000:205'), slow);
  start('::ffff:192.0.2.6');
});

test('link-local peers are charged by network with or without a zone', () => {
  const start = starts();
  for (let i = 0; i < 10; ++i) start('fe80::1%en0');
  assert.throws(() => start('fe80::2'), slow);
  start('192.0.2.5');
});

test('the trusted proxy matches in either IPv4 form', () => {
  for (const address of ['127.0.0.1', '::ffff:127.0.0.1']) {
    for (const peer of ['127.0.0.1', '::ffff:127.0.0.1']) {
      const start = starts({ address, header: 'X-Real-IP' });
      for (let i = 0; i < 10; ++i) start(peer, '192.0.2.5');
      assert.throws(() => start(peer, '::ffff:192.0.2.5'), slow);
      start(peer, '192.0.2.6');
    }
  }
});

test('an IPv6 proxy is matched by its full address, not its network', () => {
  const start = starts({ address: '2001:db8::1', header: 'X-Real-IP' });
  for (let i = 0; i < 10; ++i) start('2001:db8::2', '192.0.2.' + i);
  assert.throws(() => start('2001:db8::2', '192.0.2.10'), slow);
  start('2001:0db8:0::1', '192.0.2.10');
});

test('a link-local address cannot be the trusted proxy', () => {
  const header = 'X-Real-IP';
  for (const address of ['fe80::1', 'FE80:0::1', 'fe9f::1', 'febf:ffff::1']) {
    assert.throws(() => starts({ address, header }), /cannot be a link-local address/);
  }
  assert.throws(() => starts({ address: 'fe80::1%en0', header }), /AUTH_TRUSTED_PROXY/);
  for (const address of ['fe7f::1', 'fec0::1', 'fe8::1', 'fd00::1']) {
    starts({ address, header })(address, '192.0.2.5');
  }
});
