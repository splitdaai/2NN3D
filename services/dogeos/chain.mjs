import {
  createPublicClient, erc721Abi, http, TransactionNotFoundError, TransactionReceiptNotFoundError,
} from 'viem';

function sameHex(actual, expected) {
  return typeof actual === 'string' && typeof expected === 'string' &&
    actual.toLowerCase() === expected.toLowerCase();
}

// Read only the game's RPC. Neither a wallet nor a contract can supply another URL.
export function createChain({ rpcUrl, chainId, confirmations, token }, transport) {
  const url = new URL(rpcUrl);
  if (url.protocol !== 'https:' || url.username || url.password || url.hash)
    throw new Error('Expected an HTTPS shop RPC');
  const client = createPublicClient({
    cacheTime: 0, ccipRead: false,
    transport: transport ?? http(url.href, {
      timeout: 2000, retryCount: 0, fetchOptions: { redirect: 'error' },
    }),
  });
  const depth = BigInt(confirmations);
  const contract = token?.contract;
  const tokenId = token && BigInt(token.tokenId);

  async function checkChain() {
    if (await client.getChainId() !== chainId) throw new Error('Wrong shop network');
  }

  async function owns(address) {
    if (!token) return true;
    await checkChain();
    const owner = await client.readContract({
      address: contract, abi: erc721Abi, functionName: 'ownerOf', args: [tokenId],
    });
    return sameHex(owner, address);
  }

  async function settlement({ address, recipient, valueWei, orderId, hash }) {
    await checkChain();
    try {
      const receipt = await client.getTransactionReceipt({ hash });
      const { blockNumber, blockHash, transactionIndex } = receipt;
      if (!sameHex(receipt.transactionHash, hash) || !/^0x[a-fA-F0-9]{64}$/.test(blockHash) ||
          blockNumber === null || blockNumber < 0n || !Number.isSafeInteger(transactionIndex) ||
          transactionIndex < 0 || !['success', 'reverted'].includes(receipt.status)) {
        throw new Error('Invalid payment receipt');
      }

      // Confirm membership by height. A detached block can still be retrieved by its hash.
      const [tx, block, tip] = await Promise.all([
        client.getTransaction({ hash }), client.getBlock({ blockNumber }), client.getBlockNumber(),
      ]);
      if (!sameHex(tx.hash, hash) || !sameHex(tx.blockHash, blockHash) ||
          tx.blockNumber !== blockNumber || tx.transactionIndex !== transactionIndex ||
          block.number !== blockNumber || !sameHex(block.hash, blockHash) ||
          !sameHex(block.transactions[transactionIndex], hash)) {
        throw new Error('Inconsistent payment block');
      }
      if (tip - blockNumber + 1n < depth) return 'pending';

      // A partial or contradictory RPC reply must never prompt a player to pay again.
      if (!sameHex(tx.from, receipt.from) ||
          (tx.to !== receipt.to && !sameHex(tx.to, receipt.to)) ||
          !Number.isSafeInteger(tx.chainId) || typeof tx.value !== 'bigint' ||
          typeof tx.input !== 'string') {
        throw new Error('Inconsistent payment details');
      }
      if (tx.chainId !== chainId || !sameHex(tx.from, address) || !sameHex(tx.to, recipient) ||
          tx.value !== BigInt(valueWei) || !sameHex(tx.input, orderId)) return 'mismatch';
      return receipt.status === 'reverted' ? 'failed' : 'settled';
    } catch (error) {
      if (error instanceof TransactionReceiptNotFoundError ||
          error instanceof TransactionNotFoundError) return 'pending';
      throw error;
    }
  }

  return { owns, settlement };
}
