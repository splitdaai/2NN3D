// A game offers one non-consumable cosmetic. All money and token policy is server-side.
import { randomBytes } from 'node:crypto';
import { DatabaseSync } from 'node:sqlite';
import { getAddress, isAddress, zeroAddress } from 'viem';
import { createChain } from './chain.mjs';
import { Failure } from './service.mjs';

function validUint(value) {
  return typeof value === 'string' && /^(0|[1-9][0-9]{0,77})$/.test(value) &&
    BigInt(value) < 2n ** 256n;
}

function checkedAddress(address) {
  if (typeof address !== 'string' || !isAddress(address) || address === zeroAddress)
    throw new Error('Invalid shop address');
  return getAddress(address);
}

function catalog(game, policy) {
  const { itemId, name, chainId, recipient, valueWei, confirmations, token } = policy;
  if (typeof itemId !== 'string' || !/^[a-z][a-z0-9-]{0,31}$/.test(itemId) ||
      itemId !== game.itemId || typeof name !== 'string' ||
      !/^[A-Za-z0-9][A-Za-z0-9 -]{0,47}$/.test(name) ||
      chainId !== game.chainId || !Number.isSafeInteger(chainId) || chainId <= 0 ||
      !validUint(valueWei) || valueWei === '0' ||
      !Number.isSafeInteger(confirmations) || confirmations < 1 ||
      (token !== undefined && !validUint(token?.tokenId))) {
    throw new Error('Invalid item, chain, price, confirmation policy or ownership requirement');
  }
  return {
    itemId, name, chainId, action: 'transfer', recipient: checkedAddress(recipient),
    valueWei, confirmations,
    token: token && { contract: checkedAddress(token.contract), tokenId: token.tokenId },
  };
}

// The owned row itself is the grant. No separate inventory mutation or callback can run twice.
// Keep a single outstanding order per player, including across reconnects and process restarts.
function ledger(database, policy) {
  const db = new DatabaseSync(database);
  try {
    db.exec(`
      CREATE TABLE IF NOT EXISTS catalog (id INTEGER PRIMARY KEY CHECK (id = 1), policy TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS orders (
        address TEXT PRIMARY KEY NOT NULL, orderId TEXT NOT NULL UNIQUE, hash TEXT,
        status TEXT NOT NULL CHECK (status IN ('ready','pending','failed','owned'))
      ) STRICT;
      CREATE UNIQUE INDEX IF NOT EXISTS payments ON orders(hash) WHERE status = 'owned';
    `);
    db.prepare('INSERT OR IGNORE INTO catalog VALUES (1, ?)').run(policy);
    if (db.prepare('SELECT policy FROM catalog').get().policy !== policy)
      throw new Error('Order database belongs to a different game or item policy');
    const read = db.prepare('SELECT * FROM orders WHERE address = ?');
    const open = db.prepare(`
      INSERT INTO orders (address, orderId, status) VALUES (?, ?, 'ready')
      ON CONFLICT(address) DO UPDATE SET orderId = excluded.orderId, hash = NULL, status = 'ready'
      WHERE status = 'failed'
    `);
    const submit = db.prepare(`
      UPDATE orders SET hash = ?, status = 'pending'
      WHERE address = ? AND orderId = ? AND status IN ('ready', 'pending')
    `);
    const rejectHash = db.prepare(`
      UPDATE orders SET hash = NULL WHERE orderId = ? AND hash = ? AND status = 'pending'
    `);
    const finish = db.prepare(`
      UPDATE orders SET status = ? WHERE orderId = ? AND hash = ? AND status = 'pending'
    `);
    return { read, open, submit, rejectHash, finish, close: () => db.close() };
  } catch (error) {
    db.close();
    throw error;
  }
}

export function createShop({ game, policy, database, chain }) {
  const item = catalog(game, policy);
  const network = chain ?? createChain({ ...item, rpcUrl: policy.rpcUrl });
  const orders = ledger(database, JSON.stringify({ game: game.id, item }));
  const get = address => orders.read.get(address);

  async function check(read) {
    try {
      return await read();
    } catch {
      throw new Failure(503, 'shop_unavailable');
    }
  }

  function submit(address, { orderId, hash }) {
    if (typeof orderId !== 'string' || !/^0x[0-9a-f]{64}$/.test(orderId) ||
        typeof hash !== 'string' || !/^0x[0-9a-fA-F]{64}$/.test(hash))
      throw new Failure(400, 'invalid_payment');
    // The wallet may replace a pending transfer. Every completion checks the same hash.
    orders.submit.run(hash.toLowerCase(), address, orderId);
    const row = get(address);
    if (row?.orderId !== orderId || row.hash !== hash.toLowerCase())
      throw new Failure(409, 'order_conflict');
  }

  async function request(action, address, body, authorize) {
    if (body.itemId !== item.itemId) throw new Failure(404, 'unknown_item');
    const allowed = ['itemId', 'address', 'chainId'];
    if (action === 'claim') allowed.push('orderId', 'hash');
    if (Object.keys(body).some(field => !allowed.includes(field)))
      throw new Failure(400, 'invalid_order');
    if (action === 'claim') submit(address, body);
    let row = get(address);
    const result = status => ({ data: { ...item, address, status, orderId: row?.orderId } });

    if (row?.status === 'pending') {
      // A confirmed mismatch discards only the hash, never the order or payment marker.
      if (!row.hash) return result('mismatch');
      const payment = { ...item, address, orderId: row.orderId, hash: row.hash };
      const status = await check(() => network.settlement(payment));
      authorize(); // Session could expire or be revoked during an RPC.
      if (status === 'pending') return result('pending');
      if (status === 'mismatch' || status === 'failed') {
        if (status === 'mismatch') orders.rejectHash.run(row.orderId, row.hash);
        else orders.finish.run('failed', row.orderId, row.hash);
        row = get(address);
        return result(row.status === 'pending' && !row.hash ? 'mismatch' : row.status);
      }
      if (status !== 'settled') throw new Failure(503, 'shop_unavailable');
    }

    const eligible = address !== item.recipient && await check(() => network.owns(address));
    authorize();
    if (!eligible) return result('ineligible');
    if (row?.status === 'pending') {
      orders.finish.run('owned', row.orderId, row.hash);
    } else if (action === 'order' && (!row || row.status === 'failed')) {
      orders.open.run(address, '0x' + randomBytes(32).toString('hex'));
    }
    row = get(address);
    return result(row?.status ?? 'available');
  }

  // A player can close the wallet page while a payment is still confirming.
  // Desktop may reconcile an existing submission, but can never initiate one.
  async function entitlement(address, authorize) {
    if (!['pending', 'owned'].includes(get(address)?.status)) return;
    const { data } = await request('item', address, { itemId: item.itemId }, authorize);
    if (data.status === 'owned') return item.itemId;
  }

  return { itemId: item.itemId, request, entitlement, close: orders.close };
}
