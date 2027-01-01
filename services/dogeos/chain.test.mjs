import assert from 'node:assert/strict';
import { test } from 'node:test';
import { custom, getAddress, numberToHex, padHex } from 'viem';
import { createChain } from './chain.mjs';

const hex = byte => '0x' + byte.repeat(32);
const account = getAddress('0x' + 'ab'.repeat(20));
const merchant = getAddress('0x' + 'cd'.repeat(20));
const policy = {
  rpcUrl: 'https://rpc.example', chainId: 6281971, confirmations: 3,
  token: { contract: '0x' + '11'.repeat(20), tokenId: '7' },
};
const order = {
  address: account, recipient: merchant, valueWei: '10000000000000001',
  orderId: hex('23'), hash: hex('45'),
};

// Replay JSON-RPC responses through the same viem formatters as the HTTPS client.
function fixture() {
  const mined = {
    from: account.toLowerCase(), to: merchant.toLowerCase(),
    blockHash: hex('67'), blockNumber: '0x40', transactionIndex: '0x1',
  };
  const rpc = {
    chain: numberToHex(policy.chainId), tip: '0x42', owner: account,
    tx: {
      ...mined, chainId: numberToHex(policy.chainId), value: numberToHex(BigInt(order.valueWei)),
      hash: order.hash, input: order.orderId, type: '0x2',
    },
    receipt: { ...mined, transactionHash: order.hash, status: '0x1' },
    block: {
      hash: mined.blockHash, number: mined.blockNumber, transactions: [hex('89'), order.hash],
    },
  };
  const transport = custom({
    async request({ method, params }) {
      switch (method) {
        case 'eth_chainId': return rpc.chain;
        case 'eth_getTransactionReceipt':
          assert.deepEqual(params, [order.hash]);
          return rpc.receipt;
        case 'eth_getTransactionByHash':
          assert.deepEqual(params, [order.hash]);
          return rpc.tx;
        case 'eth_blockNumber': return rpc.tip;
        case 'eth_getBlockByNumber':
          assert.deepEqual(params, ['0x40', false]);
          return rpc.block;
        case 'eth_call':
          assert.equal(params[0].to, policy.token.contract);
          assert.equal(params[0].data, '0x6352211e' + '7'.padStart(64, '0'));
          assert.equal(params[1], 'latest');
          return padHex(rpc.owner);
        default: throw new Error('Unexpected RPC method');
      }
    },
  }, { retryCount: 0 });
  return { rpc, ...createChain(policy, transport) };
}

test('wait for the configured depth before settling a transfer or a revert', async () => {
  const { rpc, settlement } = fixture();
  rpc.tip = '0x41';
  assert.equal(await settlement(order), 'pending');
  rpc.receipt.status = '0x0';
  assert.equal(await settlement(order), 'pending');
  rpc.receipt.status = '0x1';
  rpc.tip = '0x42';
  assert.equal(await settlement(order), 'settled');
  rpc.receipt.status = '0x0';
  assert.equal(await settlement(order), 'failed');
});

test('missing receipts and transactions stay pending', async () => {
  for (const part of ['tx', 'receipt']) {
    const { rpc, settlement } = fixture();
    rpc[part] = null;
    assert.equal(await settlement(order), 'pending');
  }
});

test('reject a different chain, payer, recipient, price or order', async () => {
  for (const change of [
    { chainId: '0x1' }, { from: merchant }, { to: account }, { to: null },
    { value: numberToHex(BigInt(order.valueWei) - 1n) }, { input: hex('24') },
  ]) {
    const { rpc, settlement } = fixture();
    Object.assign(rpc.tx, change);
    if ('from' in change || 'to' in change) Object.assign(rpc.receipt, change);
    assert.equal(await settlement(order), 'mismatch');
    rpc.receipt.status = '0x0';
    assert.equal(await settlement(order), 'mismatch');
  }
});

test('never finalize inconsistent receipts or transactions displaced by a reorg', async () => {
  for (const [part, change] of [
    ['receipt', { transactionHash: hex('46') }], ['receipt', { status: undefined }],
    ['tx', { hash: hex('47') }], ['tx', { blockHash: hex('68') }],
    ['tx', { blockNumber: '0x41' }], ['tx', { transactionIndex: '0x0' }],
    ['block', { hash: hex('68') }], ['block', { transactions: [order.hash] }],
    ['receipt', { from: merchant }], ['receipt', { to: account }],
    ['tx', { chainId: undefined }], ['tx', { value: undefined }], ['tx', { input: undefined }],
  ]) {
    const { rpc, settlement } = fixture();
    Object.assign(rpc[part], change);
    await assert.rejects(settlement(order), /Invalid payment receipt|Inconsistent payment/);
  }
});

test('reject an unexpected RPC chain for both payment and ownership', async () => {
  const { rpc, settlement, owns } = fixture();
  rpc.chain = '0x1';
  await assert.rejects(settlement(order), /Wrong shop network/);
  await assert.rejects(owns(account), /Wrong shop network/);
  assert.throws(() => createChain({ ...policy, rpcUrl: 'http://rpc.example' }), /HTTPS/);
});

test('ownership follows transfers of the configured ERC-721 on the active network', async () => {
  const { rpc, owns } = fixture();
  assert.equal(await owns(account), true);
  rpc.owner = merchant;
  assert.equal(await owns(account), false);
  assert.equal(await owns(merchant), true);
});

test('RPC outages never imply payment failure or proof of ownership', async () => {
  const offline = { async request() { throw new Error('offline'); } };
  const unavailable = custom(offline, { retryCount: 0 });
  const { owns, settlement } = createChain(policy, unavailable);
  await assert.rejects(owns(account), /offline/);
  await assert.rejects(settlement(order), /offline/);
});
