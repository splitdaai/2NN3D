import assert from 'node:assert/strict';
import { test } from 'node:test';
import { privateKeyToAccount } from 'viem/accounts';
import { createLimiter } from './limits.mjs';
import { createService } from './service.mjs';

const game = { id: 'drive', name: 'Drive', webPath: '/game', pairPath: '/pair', chainId: 1 };
const site = new URL('https://game.example');
const signer = privateKeyToAccount('0x' + '33'.repeat(32));
const account = { address: signer.address, chainId: 1 };
const busy = { status: 503, message: 'busy' };

test('the address table has a hard limit and releases expired budgets', () => {
  let now = 0;
  const limit = createLimiter(() => now, { address: '127.0.0.1', header: 'X-Real-IP' });
  const charge = n => limit({
    url: '/auth/challenge',
    socket: { remoteAddress: '127.0.0.1' },
    headersDistinct: { 'x-real-ip': [`2001:db8:0:${n.toString(16)}::1`] },
  });
  for (let i = 1; i <= 4096; ++i) charge(i);
  assert.throws(() => charge(4097), busy);
  charge(1);
  now += 60_000;
  charge(4097);
});

test('the 4097th pairing waits for a slot', () => {
  let now = 0;
  const { dispatch } = createService(site, game, () => now);
  const start = () => dispatch('/auth/desktop/start', null, {});
  for (let i = 0; i < 4096; ++i) start();
  assert.throws(start, busy);
  now += 300_000;
  start();
});

test('full ticket storage rejects both challenge and session issuance without losing approval', async () => {
  let now = Date.UTC(2026, 0, 1);
  const { dispatch } = createService(site, game, () => now);
  const { code, deviceCode } = dispatch('/auth/desktop/start', null, {}).data;
  const { cookie, data: { message } } = dispatch('/auth/challenge', null, { ...account, code });
  const signature = await signer.signMessage({ message });
  await dispatch('/auth/verify', cookie, { ...account, message, signature });
  dispatch('/auth/approve', cookie, { ...account, code });
  const begin = () => dispatch('/auth/challenge', null, account);
  for (let i = 0; i < 4096; ++i) begin();
  assert.throws(begin, busy);
  now += 5000;
  const redeem = () => dispatch('/auth/desktop/redeem', deviceCode, {});
  assert.throws(redeem, busy);
  now += 120_000;
  assert.equal(redeem().data.address, account.address);
});
