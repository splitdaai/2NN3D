const { game } = __GAME_CONFIG__;
const word = value => typeof value === 'string' && /^0x[\da-f]{64}$/i.test(value);

// The wallet adapter can request exactly one action. Never forward an RPC object or
// additional service fields. A hash acknowledges submission, not settlement.
export function sendTransfer(provider, { address, recipient, valueWei, chainId, orderId }) {
  return provider.request({
    method: 'eth_sendTransaction',
    params: [{ from: address, to: recipient, value: '0x' + BigInt(valueWei).toString(16),
               chainId: '0x' + chainId.toString(16), data: orderId }],
  });
}

function valid(item, account) {
  return item?.itemId === game.itemId && item.chainId === account.chainId &&
    typeof item.address === 'string' && item.address.toLowerCase() === account.address.toLowerCase() &&
    typeof item.name === 'string' && item.name && item.action === 'transfer' &&
    typeof item.recipient === 'string' && /^0x[\da-f]{40}$/i.test(item.recipient) &&
    !/^0x0{40}$/i.test(item.recipient) && typeof item.valueWei === 'string' &&
    /^[1-9]\d{0,77}$/.test(item.valueWei) && BigInt(item.valueWei) < 2n ** 256n &&
    Number.isSafeInteger(item.confirmations) && item.confirmations > 0 &&
    (['available', 'ineligible'].includes(item.status) ||
      (['ready', 'pending', 'mismatch', 'owned', 'failed'].includes(item.status) && word(item.orderId)));
}

// Only public identifiers enter storage. A marker without a hash means the wallet
// may already have sent payment. Never turn an interrupted approval into a new prompt.
function saved(key) {
  try {
    const entry = JSON.parse(localStorage.getItem(key));
    if (word(entry?.orderId)) return entry;
  } catch { /* Reading status still works if the browser blocks storage. */ }
}

function replace(key, prior, next) {
  try {
    // Late replies, including conflicts, must not overwrite a newer attempt.
    if (JSON.stringify(saved(key)) !== JSON.stringify(prior)) return false;
    if (next) localStorage.setItem(key, JSON.stringify(next));
    else localStorage.removeItem(key);
    return true;
  } catch { return false; }
}

export function createOrders(session, render) {
  const { account, playerId, live, request, item, transfer } = session;
  const key = 'payment:' + playerId + ':' + account.chainId + ':' + game.itemId;
  let busy = false;
  let review;

  async function check(route = 'item') {
    if (busy || !live()) return;
    busy = true;
    const entry = saved(key);
    let receipt = word(entry?.hash) && { orderId: entry.orderId, hash: entry.hash };
    try {
      let result;
      try {
        result = await request(receipt ? 'claim' : route, receipt || undefined);
      } catch (error) {
        // Another tab may already have finished or replaced this order.
        if (!receipt || error.status !== 409 || !live()) throw error;
        replace(key, entry, { orderId: entry.orderId, recorded: true });
        receipt = undefined;
        result = await request('item');
      }
      if (!live()) return;
      if (!valid(result, account)) throw new Error();
      if (receipt) {
        if (receipt.orderId !== result.orderId ||
            !['owned', 'pending', 'mismatch', 'failed', 'ineligible'].includes(result.status)) throw new Error();
        // Keep the order ID so stale review tabs cannot send a second payment.
        replace(key, entry, { orderId: receipt.orderId, recorded: true });
      }
      if (!item(result.status === 'owned' ? game.itemId : '')) throw new Error();
      let { status } = result;
      const marker = saved(key);
      if (status === 'ready') {
        if (marker?.orderId === result.orderId) {
          status = marker.recorded || marker.hash ? 'retry' : 'uncertain';
        } else if (route !== 'order' && result.orderId !== review?.orderId) {
          status = 'available';
        }
      }
      review = status === 'ready' ? result : undefined;
      render({ status, result, marker });
    } catch {
      if (live()) {
        item('');
        review = undefined;
        render({ status: receipt ? 'retry' : 'unavailable' });
      }
    } finally {
      busy = false;
    }
  }

  function recover(marker, orderId, hash) {
    if (busy || !live() || (hash !== null && !word(hash))) return;
    replace(key, marker, hash && { orderId, hash });
    return check();
  }

  // Persist before calling the provider synchronously from the final review click.
  async function approve(order, marker) {
    if (busy || !live() || !review || order !== review) return;
    const pending = { orderId: order.orderId, attempt: crypto.randomUUID() };
    if (!replace(key, marker, pending)) {
      if (saved(key)) return check();
      return render({ status: 'storage' });
    }
    busy = true;
    review = undefined;
    render({ status: 'sending', result: order });
    try {
      const hash = await transfer(order);
      if (!word(hash)) throw new Error();
      replace(key, pending, { orderId: order.orderId, hash });
    } catch (error) {
      if (error?.code === 4001 && replace(key, pending, undefined)) {
        if (live()) render({ status: 'declined', result: order });
        return;
      }
      // A lost result is indistinguishable from a sent payment. Reconcile below.
    } finally {
      busy = false;
    }
    await check();
  }

  return { check, approve, recover };
}
