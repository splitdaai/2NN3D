import { WalletConnectProvider, useWalletHost, useWalletConnect, useAccount, useDogeOSAuth }
  from '@dogeos/dogeos-sdk';
import '@dogeos/dogeos-sdk/style.css';
import { sendTransfer } from './orders.js';

const { clientId, game } = __GAME_CONFIG__;
const chikyu = {
  id: 6281971, name: 'DogeOS Chikyū Testnet', testnet: true,
  nativeCurrency: { name: 'DOGE', symbol: 'DOGE', decimals: 18 },
  rpcUrls: { default: { http: ['https://rpc.testnet.dogeos.com/'] } },
};
const chain = game.network ?? chikyu;
if (game.chainId !== chain.id) throw new Error('Configure the matching EVM network');
const config = {
  clientId, chains: { evm: [chain] }, defaultConnectChain: 'evm',
  login: {
    basicLogins: ['email', 'externalWallets'],
    socialLogins: [{ type: 'google' }, { type: 'x' }],
  },
  autoRestore: false, persistConnection: false,
};

export function Provider({ children }) {
  return <WalletConnectProvider config={config}>{children}</WalletConnectProvider>;
}

export function useWallet() {
  const { connect, isNativeHost } = useWalletHost();
  const { disconnect } = useWalletConnect();
  const { logout: logoutMyDoge } = useDogeOSAuth();
  const { address, chainId, chainType, signMessage, currentWallet, currentProvider } = useAccount();
  return { connect, disconnect, logoutMyDoge, isNativeHost, address, chainId, chainType, signMessage,
           embedded: currentWallet?.isEmbeddedWallet,
           transfer: order => sendTransfer(currentProvider, order) };
}
