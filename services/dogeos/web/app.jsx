import { Component, lazy, Suspense, useLayoutEffect, useState } from 'react';
import { flushSync } from 'react-dom';
import { createRoot } from 'react-dom/client';
import './style.css';

const { origin, game, script } = __GAME_CONFIG__;
const pairing = location.pathname === game.pairPath;
const root = createRoot(document.getElementById('wallet'));
const stage = document.getElementById('game');
const Wallet = lazy(() => import('./panel.jsx'));

class WalletError extends Component {
  state = { failed: false };
  static getDerivedStateFromError() { return { failed: true }; }
  render() {
    return this.state.failed ? <p role="alert">Wallet unavailable. Reload to try again.</p>
                             : this.props.children;
  }
}

function Host({ begin }) {
  const [open, setOpen] = useState(pairing);
  const [loaded, setLoaded] = useState(pairing);
  const [signed, setSigned] = useState(false);

  useLayoutEffect(() => {
    if (pairing || !open) return;
    stage.inert = true;
    if (document.pointerLockElement) document.exitPointerLock();
    document.querySelector('#panel').focus();
    return () => { stage.inert = false; };
  }, [open]);

  function close() {
    setOpen(false);
    // The next deliberate canvas click can capture the pointer.
    requestAnimationFrame(() => stage.querySelector('canvas')?.focus());
  }

  return <>
    {!pairing && <header hidden={open}>
      <strong>{game.name}</strong>
      <span>Esc to release mouse</span>
      <button onClick={() => { setLoaded(true); setOpen(true); }}>
        {signed ? 'Signed in' : 'Sign in'} · DogeOS
      </button>
    </header>}
    <section id="panel" hidden={!open} tabIndex={-1} aria-label="DogeOS">
      <div className="card">
        <div className="brand"><i aria-hidden="true">Ð</i>DogeOS / {game.name}</div>
        {loaded && <WalletError>
          <Suspense fallback={<p role="status">Loading wallet…</p>}>
            <Wallet begin={begin} open={open} setSigned={setSigned} />
          </Suspense>
        </WalletError>}
        {!pairing && <button className="back" onClick={close}>Return to game</button>}
      </div>
    </section>
  </>;
}

if (location.origin !== origin || (!pairing && location.pathname !== game.webPath)) {
  stage.textContent = 'This page needs the configured game origin and path.';
} else if (pairing) {
  document.title = 'Approve ' + game.name;
  root.render(<Host />);
} else {
  document.title = game.name;
  const canvas = document.createElement('canvas');
  canvas.id = 'canvas';
  canvas.tabIndex = 0;
  canvas.setAttribute('aria-label', game.name);
  canvas.addEventListener('contextmenu', event => event.preventDefault());
  stage.append(canvas);
  // SDL can defer a lock request to the next gesture, including a wallet click.
  // Only a new press on the game may grant capture after opening the panel.
  let capture = false;
  document.addEventListener('pointerdown', event => {
    capture = !stage.inert && event.target === canvas;
  }, true);
  document.addEventListener('pointerlockchange', () => {
    if (!document.pointerLockElement) capture = false;
    else if (!capture || stage.inert) document.exitPointerLock();
  });
  // SDL listens on window. Leave wallet controls (including SDK portals) their keys.
  // Let keyup through so a movement key held while opening cannot stay latched.
  for (const type of ['keydown', 'keypress']) {
    document.addEventListener(type, event => {
      if (stage.inert || event.target.closest?.('#wallet')) event.stopPropagation();
    });
  }
  // The engine owns the canvas for its lifetime, independently of React.
  let generation = 0;
  window.Module = {
    canvas,
    locateFile: name => '/' + name,
    dogeos: {
      attach(begin) { root.render(<Host key={++generation} begin={begin} />); },
      detach() { flushSync(() => root.render(null)); },
    },
  };
  const entry = document.createElement('script');
  entry.src = script;
  entry.onerror = () => { stage.textContent = 'Could not load ' + game.name; };
  document.body.append(entry);
}
