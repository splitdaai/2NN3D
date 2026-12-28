import { createHash, randomBytes } from 'node:crypto';
import { getAddress, isAddress, verifyMessage, zeroAddress } from 'viem';
import { createSiweMessage, parseSiweMessage, validateSiweMessage } from 'viem/siwe';

function pagePath(path) {
  return typeof path === 'string' && /^\/(?!\/)[a-zA-Z0-9_./-]*$/.test(path) &&
    !path.split('/').some(part => part === '.' || part === '..');
}

// Copy policy at startup. Request data cannot select a game, origin, chain or signing purpose.
export function createWallet({ origin, host }, { id, name, chainId, webPath, pairPath }) {
  if (typeof id !== 'string' || !/^[a-z][a-z0-9-]{0,62}$/.test(id) ||
      typeof name !== 'string' || !/^[A-Za-z0-9][A-Za-z0-9 ._-]{0,63}$/.test(name) ||
      !Number.isSafeInteger(chainId) || chainId <= 0 || chainId > 0xffffffff ||
      !pagePath(webPath) || !pagePath(pairPath) || webPath === pairPath) {
    throw new Error('Invalid game id, name, chainId, webPath or pairPath');
  }

  function account({ address, chainId: chain }) {
    if (chain !== chainId || typeof address !== 'string' || !isAddress(address)) return null;
    return address === zeroAddress ? null : getAddress(address);
  }

  function player(address) {
    const identity = id + ':' + address.toLowerCase();
    const playerId = createHash('sha256').update(identity).digest('base64url');
    return { playerId, address, chainId };
  }

  function challenge(address, code, now, expiresAt) {
    const fields = {
      scheme: 'https',
      domain: host,
      uri: origin + (code ? pairPath : webPath),
      address,
      chainId,
      statement: code
        ? `Sign in to ${name} on the desktop displaying ${code}. Only continue on your own device.`
        : `Sign in to ${name} in this browser.`,
      version: '1',
      nonce: randomBytes(24).toString('hex'),
      issuedAt: new Date(now),
      expirationTime: new Date(expiresAt),
    };
    return { fields, message: createSiweMessage(fields) };
  }

  async function provesWallet(attempt, body, now) {
    const { fields, message } = attempt;
    if (account(body) !== fields.address || body.message !== message ||
        typeof body.signature !== 'string' || !/^0x[0-9a-fA-F]{130}$/.test(body.signature)) {
      return false;
    }

    // Parse and sign-check only the exact bytes retained at issuance.
    const parsed = parseSiweMessage(message);
    if (parsed.uri !== fields.uri || parsed.statement !== fields.statement ||
        parsed.version !== fields.version ||
        parsed.issuedAt?.getTime() !== fields.issuedAt.getTime() ||
        parsed.expirationTime?.getTime() !== attempt.expiresAt || now < fields.issuedAt.getTime() ||
        !validateSiweMessage({ ...fields, message: parsed, time: new Date(now) })) {
      return false;
    }
    try {
      return await verifyMessage({ address: fields.address, message, signature: body.signature });
    } catch {
      // Invalid signature encodings can throw. Never return the library error or its inputs.
      return false;
    }
  }

  return { account, player, challenge, provesWallet };
}
