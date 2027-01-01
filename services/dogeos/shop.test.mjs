import assert from 'node:assert/strict';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { privateKeyToAccount } from 'viem/accounts';
import { createService } from './service.mjs';
import { createShop } from './shop.mjs';

const origin = new URL('https://game.example');
const game = {
  id: 'rover', name: 'Rover', webPath: '/rover.html', pairPath: '/pair',
  chainId: 6281971, itemId: 'trail-badge',
};
const policy = {
  itemId: game.itemId, name: 'Trail badge', chainId: game.chainId, valueWei: '10000000000000000',
  recipient: '0x' + '33'.repeat(20), confirmations: 3, rpcUrl: 'https://rpc.example',
  token: { contract: '0x' + '44'.repeat(20), tokenId: '7' },
};
const wallet = privateKeyToAccount('0x' + '11'.repeat(32));
const other = privateKeyToAccount('0x' + '22'.repeat(32));
const hash = '0x' + 'ab'.repeat(32);
const account = { address: wallet.address, chainId: game.chainId };
const item = { ...account, itemId: game.itemId };
const order = '/auth/shop/order';
const claim = '/auth/shop/claim';
const status = '/auth/shop/item';

function fixture(t, recipient = policy.recipient) {
  const dir = mkdtempSync(join(tmpdir(), 'nn3d-orders-'));
  const database = join(dir, 'orders.db');
  let now = Date.UTC(2026, 0, 1);
  let shop;
  let service;
  const chain = { owns: async () => true, settlement: async () => 'settled' };
  const dispatch = async (...args) => service.dispatch(...args);
  function restart() {
    shop?.close();
    shop = createShop({ game, policy: { ...policy, recipient }, database, chain });
    service = createService(origin, game, () => now, {}, shop);
  }
  t.after(() => {
    shop?.close();
    rmSync(dir, { recursive: true, force: true });
  });
  restart();

  async function sign(signer = wallet, code) {
    const identity = { address: signer.address, chainId: game.chainId, ...(code && { code }) };
    const attempt = await dispatch('/auth/challenge', null, identity);
    const { message } = attempt.data;
    const signature = await signer.signMessage({ message });
    const result = await dispatch('/auth/verify', attempt.cookie, { ...identity, message, signature });
    if (code) assert.equal(result.data.shopItem, undefined);
    else assert.equal(result.data.shopItem, game.itemId);
    return result.cookie ?? attempt.cookie;
  }
  return { chain, database, dispatch, restart, sign, advance: ms => { now += ms; } };
}

test('commerce is optional, rejects client policy, and requires the exact signed player', async t => {
  const plain = createService(origin, game);
  assert.throws(() => plain.dispatch(order, null, item), { status: 404 });
  const { dispatch, sign, chain } = fixture(t);
  const browser = await sign();
  const second = await sign(other);
  for (const path of [order, claim, status]) {
    await assert.rejects(dispatch(path, null, item), { status: 401 });
    await assert.rejects(dispatch(path, second, item), { status: 401 });
    await assert.rejects(dispatch(path, browser, { ...item, chainId: 1 }), { status: 401 });
    await assert.rejects(dispatch(path, browser, { ...item, itemId: 'other' }), { status: 404 });
  }
  for (const field of ['recipient', 'action', 'valueWei', 'data', 'confirmations', 'rpcUrl']) {
    await assert.rejects(dispatch(order, browser, { ...item, [field]: 'override' }), { status: 400 });
  }
  chain.owns = async () => false;
  assert.equal((await dispatch(order, browser, item)).data.status, 'ineligible');
  chain.owns = async address => address === account.address;
  const { data } = await dispatch(order, browser, item);
  assert.match(data.orderId, /^0x[0-9a-f]{64}$/);
  assert.equal(data.action, 'transfer');
  assert.equal(data.recipient, policy.recipient);
  assert.equal(data.valueWei, policy.valueWei);
  assert.equal(data.confirmations, 3);
  assert.equal(data.rpcUrl, undefined);
  const wrong = { ...item, address: other.address, orderId: data.orderId, hash };
  await assert.rejects(dispatch(claim, second, wrong), { status: 409 });
  await assert.rejects(dispatch(claim, browser, { ...item, orderId: data.orderId, hash: 'x' }),
                       { status: 400 });
});

test('a submitted payment survives RPC failure, restart and simultaneous retries exactly once', async t => {
  const { dispatch, sign, chain, restart } = fixture(t);
  const first = await sign();
  const { data: quote } = await dispatch(order, first, item);
  assert.deepEqual((await dispatch(order, first, item)).data, quote);
  const payment = { ...item, orderId: quote.orderId, hash };
  chain.settlement = async () => { throw new Error('offline'); };
  await assert.rejects(dispatch(claim, first, payment), { status: 503 });
  restart();
  await assert.rejects(dispatch(status, first, item), { status: 401 });
  const browser = await sign();
  chain.settlement = async () => 'pending';
  assert.equal((await dispatch(order, browser, item)).data.status, 'pending');
  const replacement = { ...payment, hash: '0x' + 'ef'.repeat(32) };
  assert.equal((await dispatch(claim, browser, replacement)).data.status, 'pending');
  chain.settlement = async tx => {
    for (const field of ['address', 'hash', 'orderId']) assert.equal(tx[field], replacement[field]);
    assert.equal(tx.valueWei, policy.valueWei);
    assert.equal(tx.recipient, policy.recipient);
    return 'settled';
  };
  const replies = await Promise.all([dispatch(claim, browser, replacement),
                                     dispatch(status, browser, item)]);
  for (const { data } of replies) assert.equal(data.status, 'owned');
  await assert.rejects(dispatch(claim, browser, payment), { status: 409 });
  restart();
  chain.settlement = async () => assert.fail('An owned item is never settled a second time');
  const again = await sign();
  for (const path of [claim, order, status]) {
    const { data } = await dispatch(path, again, path === claim ? replacement : item);
    assert.equal(data.orderId, quote.orderId);
    assert.equal(data.status, 'owned');
  }
});

test('the merchant cannot open an order to pay itself', async t => {
  const { dispatch, sign } = fixture(t, account.address);
  const { data } = await dispatch(order, await sign(), item);
  assert.equal(data.status, 'ineligible');
  assert.equal(data.orderId, undefined);
});

test('an unrelated confirmed hash leaves the original order open for the correct hash', async t => {
  const { dispatch, sign, chain, restart } = fixture(t);
  const browser = await sign();
  const { data: { orderId } } = await dispatch(order, browser, item);
  chain.settlement = async tx => tx.hash === hash ? 'settled' : 'mismatch';
  const wrong = { ...item, orderId, hash: '0x' + 'ef'.repeat(32) };
  assert.equal((await dispatch(claim, browser, wrong)).data.status, 'mismatch');
  restart();
  const again = await sign();
  const { data } = await dispatch(order, again, item);
  assert.equal(data.status, 'mismatch');
  assert.equal(data.orderId, orderId);
  const paid = await dispatch(claim, again, { ...item, orderId, hash });
  assert.equal(paid.data.status, 'owned');
  await assert.rejects(dispatch(claim, again, wrong), { status: 409 });
});

test('a late response for the original hash cannot finalize a replacement', async t => {
  const { dispatch, sign, chain } = fixture(t);
  const browser = await sign();
  const { data: { orderId } } = await dispatch(order, browser, item);
  const original = { ...item, orderId, hash };
  const replacement = { ...original, hash: '0x' + 'ef'.repeat(32) };
  for (const outcome of ['failed', 'settled', 'mismatch']) {
    const wait = Promise.withResolvers();
    chain.settlement = tx => tx.hash === hash ? wait.promise : 'pending';
    const late = dispatch(claim, browser, original);
    assert.equal((await dispatch(claim, browser, replacement)).data.status, 'pending');
    wait.resolve(outcome);
    assert.equal((await late).data.status, 'pending');
  }
  chain.settlement = async tx => tx.hash === replacement.hash ? 'settled' : 'failed';
  assert.equal((await dispatch(status, browser, item)).data.status, 'owned');
});

test('a failed transaction never grants and only explicit review starts another order', async t => {
  const { dispatch, sign, chain } = fixture(t);
  const browser = await sign();
  const { data: quote } = await dispatch(order, browser, item);
  const payment = { ...item, orderId: quote.orderId, hash };
  chain.settlement = async () => 'failed';
  assert.equal((await dispatch(claim, browser, payment)).data.status, 'failed');
  assert.equal((await dispatch(status, browser, item)).data.status, 'failed');
  const next = await dispatch(order, browser, item);
  assert.equal(next.data.status, 'ready');
  assert.notEqual(next.data.orderId, quote.orderId);
  await assert.rejects(dispatch(claim, browser, payment), { status: 409 });
});

test('logout or expiry during a chain read prevents a stale grant', async t => {
  const { dispatch, sign, chain, advance } = fixture(t);
  const browser = await sign();
  const { data: quote } = await dispatch(order, browser, item);
  const payment = { ...item, orderId: quote.orderId, hash };
  const wait = Promise.withResolvers();
  chain.settlement = () => wait.promise;
  const response = dispatch(claim, browser, payment);
  await dispatch('/auth/logout', browser, {});
  wait.resolve('settled');
  await assert.rejects(response, { status: 401 });
  const again = await sign();
  chain.owns = async () => { advance(3_600_000); return true; };
  await assert.rejects(dispatch(status, again, item), { status: 401 });
  chain.settlement = async () => 'pending';
  assert.equal((await dispatch(status, await sign(), item)).data.status, 'pending');
});

test('desktop consumes only a current entitlement, including after ownership changes', async t => {
  const { dispatch, sign, chain, advance } = fixture(t);
  const browser = await sign();
  const { data: quote } = await dispatch(order, browser, item);
  const payment = { ...item, orderId: quote.orderId, hash };
  chain.owns = async () => false;
  assert.equal((await dispatch(claim, browser, payment)).data.status, 'ineligible');
  await dispatch('/auth/logout', browser, {});
  chain.owns = async () => true;
  chain.settlement = async () => 'pending';

  const start = await dispatch('/auth/desktop/start', null, {});
  const { code, deviceCode } = start.data;
  const review = await sign(wallet, code);
  await assert.rejects(dispatch(order, review, item), { status: 401 });
  await dispatch('/auth/approve', review, { ...account, code });
  advance(5000);
  const { data } = await dispatch('/auth/desktop/redeem', deviceCode, {});
  assert.equal(data.itemId, undefined);
  await assert.rejects(dispatch(claim, data.token, payment), { status: 401 });
  const check = async () => (await dispatch('/auth/desktop/session', data.token, {})).data;
  chain.settlement = async () => 'settled';
  assert.equal((await check()).itemId, game.itemId);
  chain.owns = async () => false;
  assert.equal((await check()).itemId, undefined);
  assert.equal((await dispatch(status, await sign(), item)).data.status, 'ineligible');
  chain.owns = async () => { throw new Error('offline'); };
  assert.equal((await check()).playerId, data.playerId);
  assert.equal((await check()).itemId, undefined);
  chain.owns = async () => true;
  assert.equal((await check()).itemId, game.itemId);
});

test('reject unsafe policies and do not reinterpret an existing ledger', t => {
  const { database } = fixture(t);
  for (const change of [
    { recipient: '0x' + '0'.repeat(40) }, { rpcUrl: 'http://example.org' }, { itemId: 'other' },
    { valueWei: '1.1' }, { valueWei: '0' }, { valueWei: (2n ** 256n).toString() },
    { chainId: 1 }, { confirmations: 0 }, { token: { contract: policy.recipient, tokenId: -1 } },
  ]) {
    assert.throws(() => createShop({ game, policy: { ...policy, ...change }, database: ':memory:' }));
  }
  assert.throws(() => createShop({ game, database, policy: { ...policy, valueWei: '1' } }),
                /different game or item policy/);
});
