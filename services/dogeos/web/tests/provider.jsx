// Only the test bundle can load this provider. Signing stays in the test process.
import { Fragment, useState, useLayoutEffect } from 'react';
import { sendTransfer } from '../orders.js';

export function Provider({ children }) {
  const [key, setKey] = useState(0);
  useLayoutEffect(() => {
    window.remount = () => setKey(value => value + 1);
    return () => { delete window.remount; };
  }, []);
  return <Fragment key={key}>{children}</Fragment>;
}

export function useWallet() {
  const [account, setAccount] = useState({});
  useLayoutEffect(() => {
    window.changeAccount = setAccount;
    return () => { delete window.changeAccount; };
  }, []);
  async function logoutMyDoge() {
    window.logoutAttempts = (window.logoutAttempts ?? 0) + 1;
    // The SDK clears the local account even when remote sign-out fails.
    setAccount({});
    if (window.failLogout) throw new Error('MyDoge unavailable');
  }
  return {
    ...account,
    isNativeHost: window.nativeHost,
    logoutMyDoge,
    async disconnect() {
      if (account.embedded) return logoutMyDoge();
      setAccount({});
    },
    async connect() {
      if (!navigator.userActivation.isActive) throw new Error('Missing gesture');
      if (window.blocked) throw new Error('Popup blocked');
      if (window.delayConnect) await new Promise(resolve => { window.finishConnect = resolve; });
      setAccount(window.testAccount);
      return window.testAccount;
    },
    transfer(order) {
      if (!navigator.userActivation.isActive) throw new Error('Missing gesture');
      return sendTransfer({ request: window.testTransfer }, order);
    },
    async signMessage({ message }) {
      if (window.rejectSign) throw Object.assign(new Error(), { code: 4001 });
      const hex = await window.signTestMessage(message);
      if (window.delaySign) await new Promise(resolve => { window.finishSign = resolve; });
      if (!window.nativeHost) return hex;
      return Uint8Array.from(hex.slice(2).match(/../g), byte => parseInt(byte, 16));
    },
  };
}
