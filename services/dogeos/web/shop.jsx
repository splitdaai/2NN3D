import { useLayoutEffect, useState } from 'react';
import { createOrders } from './orders.js';

const { game } = __GAME_CONFIG__;
const network = game.network ?? {
  name: 'DogeOS Chikyū Testnet', nativeCurrency: { decimals: 18, symbol: 'DOGE' },
};

function price(wei) {
  const { decimals, symbol } = network.nativeCurrency;
  const digits = wei.padStart(decimals + 1, '0');
  const point = digits.length - decimals;
  const fraction = digits.slice(point).replace(/0+$/, '');
  return digits.slice(0, point) + (fraction ? '.' + fraction : '') + ' ' + symbol;
}

const messages = {
  checking: 'Checking item…',
  owned: 'Unlocked in game.',
  ineligible: 'This wallet does not currently meet the ownership requirement.',
  declined: 'Payment declined. You can keep playing.',
  failed: 'Payment reverted. Check the transaction before trying again.',
  mismatch: 'That transaction does not match this order. Enter the correct hash without paying again.',
  uncertain: 'Payment status unknown. Check your wallet history for this order.',
  storage: 'Enable browser storage before paying so you can recover an interrupted transfer.',
  sending: 'Confirm the transfer in your wallet.',
  pending: 'Waiting for payment confirmation. You can return to the game.',
  retry: 'Payment submitted. Reconnect to check it without paying again.',
  unavailable: 'Item status unavailable. You can keep playing.',
};

export function Shop({ session }) {
  const [{ status, result, marker }, render] = useState({ status: 'checking' });
  const [hash, setHash] = useState('');
  const [orders] = useState(() => createOrders(session, render));

  useLayoutEffect(() => {
    const refresh = () => { if (!document.hidden) orders.check(); };
    orders.check();
    const timer = setInterval(refresh, 30_000);
    window.addEventListener('focus', refresh);
    document.addEventListener('visibilitychange', refresh);
    return () => {
      clearInterval(timer);
      window.removeEventListener('focus', refresh);
      document.removeEventListener('visibilitychange', refresh);
    };
  }, [orders]);

  return <section className="shop" aria-label="Optional item">
    {result && <strong>{result.name}</strong>}
    {messages[status] && <p role="status">{messages[status]}</p>}
    {status === 'ready' && <>
      <p>Transfer {price(result.valueWei)} plus network fees on {network.name}
        {' '}(chain {result.chainId}).</p>
      Recipient <code>{result.recipient}</code>
      Order <code>{result.orderId}</code>
      <p>Requires {result.confirmations} confirmation{result.confirmations === 1 ? '' : 's'}.</p>
      <button onClick={() => orders.approve(result, marker)}>Approve in wallet</button>
    </>}
    {['uncertain', 'pending', 'mismatch'].includes(status) && <>
      Order <code>{result.orderId}</code>
      <label>Existing transaction hash
        <input autoComplete="off" spellCheck="false" value={hash} placeholder="0x…"
          onChange={event => setHash(event.target.value.trim())} />
      </label>
      <button disabled={!/^0x[\da-fA-F]{64}$/.test(hash)}
        onClick={() => orders.recover(marker, result.orderId, hash)}>Verify existing payment</button>
      {status === 'uncertain' &&
        <button className="secondary" onClick={() => orders.recover(marker, result.orderId, null)}>
          I checked and did not pay
        </button>}
    </>}
    {['available', 'failed', 'declined'].includes(status) &&
      <button onClick={() => orders.check('order')}>Review purchase</button>}
    {['pending', 'retry', 'ineligible', 'uncertain', 'unavailable', 'storage'].includes(status) &&
      <button onClick={() => orders.check()}>Check status</button>}
  </section>;
}
