import { useLayoutEffect, useState } from 'react';
import { Provider, useWallet } from 'wallet-adapter';
import { createFlow } from './flow.js';
import { Shop } from './shop.jsx';

const { game } = __GAME_CONFIG__;
const status = {
  connecting: 'Waiting for your wallet…',
  linked: 'Wallet connected. Requesting a message…',
  ready: 'Wallet connected. Sign the message to verify your account.',
  signing: 'Check the message in your wallet.',
  verifying: 'Verifying your signature…',
  signed: 'Signed in to ' + game.name + '.',
  review: 'Check the account and code against your own game.',
  deciding: 'Sending your decision…',
  closing: 'Signing out…',
  disconnecting: 'Disconnecting wallet…',
  approved: 'Approved. Return to your desktop game.',
  denied: 'Access denied. You can close this page.',
};

function Panel({ begin, open, setSigned }) {
  const wallet = useWallet();
  const [input, setInput] = useState('');
  const [logoutUnconfirmed, setLogoutUnconfirmed] = useState(false);
  const [state, render] = useState({ phase: 'idle' });
  const [flow] = useState(() => createFlow(begin, render));
  const { phase, address, notice } = state;
  const desktop = !begin;
  const raw = input.toUpperCase().replace(/[\s-]/g, '');
  const valid = /^[A-HJ-NP-Z2-9]{10}$/.test(raw);
  const code = raw.slice(0, 5) + '-' + raw.slice(5);

  useLayoutEffect(() => { flow.update(wallet); });
  useLayoutEffect(() => {
    setSigned(phase === 'signed');
    if (!open && phase !== 'signed') flow.stop('cancelled', 'Sign-in cancelled.');
  }, [flow, open, phase, setSigned]);
  useLayoutEffect(() => {
    const leave = () => flow.stop('cancelled', 'Sign-in ended.');
    const resume = () => { if (!document.hidden) flow.refresh(); };
    window.addEventListener('pagehide', leave);
    document.addEventListener('visibilitychange', resume);
    return () => {
      window.removeEventListener('pagehide', leave);
      document.removeEventListener('visibilitychange', resume);
      flow.stop('cancelled');
    };
  }, [flow]);

  // A social session may reconnect on page load. Only an explicit player action
  // may sign out of MyDoge. Game logout and returning to the canvas never do so.
  const connected = !wallet.isNativeHost && phase === 'idle' &&
    !(logoutUnconfirmed && wallet.embedded) && wallet.address;
  async function disconnect(social) {
    render({ phase: 'disconnecting' });
    try {
      if (social) {
        await wallet.logoutMyDoge();
        setLogoutUnconfirmed(false);
      } else {
        await wallet.disconnect();
      }
      render({ phase: 'idle' });
    } catch {
      // The SDK can clear the wallet before remote logout fails. Keep that warning
      // independent of later attempts with an external wallet.
      if (social) {
        setLogoutUnconfirmed(true);
        render({ phase: 'idle' });
      } else {
        render({ phase: 'idle', notice: 'Could not disconnect the wallet. Please try again.' });
      }
    }
  }

  const invitation = wallet.isNativeHost
    ? 'Connect MyDoge, then sign a message. No transaction is required.'
    : 'Use email, Google or X for your MyDoge wallet, or connect another wallet. ' +
      'You’ll sign a message to verify your account.';
  return <>
    <h1>{desktop ? 'Desktop sign-in' : phase === 'signed' ? 'Player verified' : 'Sign in'}</h1>
    {phase === 'idle' && desktop && <label>
      Enter the code shown in {game.name}
      <input autoComplete="off" spellCheck="false" placeholder="ABCDE-FG234" maxLength={20}
        value={input} onChange={event => setInput(event.target.value)} />
    </label>}
    {state.code && <output>{state.code}</output>}
    {(address || connected) && <code>{address || connected}</code>}
    <p role="status">{notice ?? status[phase] ?? (connected
      ? 'Continue with this account or disconnect to choose another wallet.' : invitation)}</p>
    {logoutUnconfirmed && <p className="warning" role="alert">
      MyDoge sign-out was not confirmed. Your login may still be active.
    </p>}
    {desktop && !['approved', 'denied'].includes(phase) &&
      <p className="warning">Only approve a code from your own device. Never use one sent to you.</p>}
    {phase === 'idle' && <button disabled={desktop && !valid}
      onClick={() => flow.connect(desktop ? code : undefined)}>
      {wallet.isNativeHost ? 'Connect MyDoge' : connected ? 'Continue with wallet' : 'Connect wallet'}
    </button>}
    {connected && <button className="secondary" onClick={() => disconnect(wallet.embedded)}>
      {wallet.embedded ? 'Sign out of MyDoge' : 'Disconnect wallet'}
    </button>}
    {logoutUnconfirmed && phase === 'idle' &&
      <button className="secondary" onClick={() => disconnect(true)}>Retry MyDoge sign-out</button>}
    {phase === 'ready' && <button onClick={flow.sign}>Sign message</button>}
    {phase === 'review' && <>
      <button onClick={() => flow.decide(true)}>Approve desktop</button>
      <button className="secondary" onClick={() => flow.decide(false)}>Deny</button>
    </>}
    {['connecting', 'linked', 'ready', 'signing', 'verifying'].includes(phase) &&
      <button className="secondary" onClick={() => flow.stop('cancelled', 'Sign-in cancelled.')}>
        Cancel
      </button>}
    {state.shop && <Shop session={state.shop} />}
    {phase === 'signed' &&
      <button className="secondary" onClick={() => flow.stop('logout', 'Signed out.')}>
        Sign out
      </button>}
  </>;
}

export default function Wallet(props) {
  return <Provider><div className="actions"><Panel {...props} /></div></Provider>;
}
