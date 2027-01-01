import { expect, test } from '@playwright/test';
import { generatePrivateKey, privateKeyToAccount } from 'viem/accounts';
import { game, site } from './site.mjs';

const account = privateKeyToAccount(generatePrivateKey());
const chainId = '0x' + game.chainId.toString(16);
const button = (page, name) => page.getByRole('button', { name, exact: true });
let local;
let transfers;

test.beforeEach(async ({ page }) => {
  local = await site(true, { shop: true });
  transfers = [];
  await page.exposeFunction('signTestMessage', message => account.signMessage({ message }));
  await page.exposeFunction('submitTestPayment', rpc => {
    transfers.push(rpc);
    local.shop.submitted = rpc.params[0];
    return '0x' + 'ab'.repeat(32);
  });
  await page.addInitScript(identity => {
    window.testAccount = identity;
    window.testTransfer = rpc => {
      if (window.decline) throw Object.assign(new Error('Declined'), { code: 4001 });
      return window.submitTestPayment(rpc);
    };
  }, { address: account.address, chainId, chainType: 'evm' });
});

test.afterEach(async () => { await local?.close(); });

async function signIn(page) {
  await page.goto(local.origin + game.webPath + '?quality=low');
  await button(page, 'Sign in · DogeOS').click();
  await button(page, 'Connect wallet').click();
  await expect(button(page, 'Review purchase')).toHaveCount(0);
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
}

async function review(page) {
  await signIn(page);
  const response = page.waitForResponse('**/auth/shop/order');
  await button(page, 'Review purchase').click();
  const order = await (await response).json();
  await expect(button(page, 'Approve in wallet')).toBeVisible();
  return order;
}

test('review precedes wallet approval and a refusal leaves the player signed in', async ({ page }) => {
  let claims = 0;
  page.on('request', req => { if (req.url().endsWith('/shop/claim')) ++claims; });
  await page.setViewportSize({ width: 375, height: 700 });
  const order = await review(page);
  const item = page.getByRole('region', { name: 'Optional item' });
  await expect(item).toContainText('Trail badge');
  await expect(item).toContainText('Transfer 0.01 DOGE');
  await expect(item).toContainText('DogeOS Chikyū Testnet (chain ' + game.chainId + ')');
  await expect(item).toContainText(local.shop.recipient);
  await expect(item).toContainText(order.orderId);
  await expect(item).toContainText('3 confirmations');
  expect(await item.evaluate(node => node.scrollWidth <= node.clientWidth)).toBe(true);
  expect(transfers).toEqual([]);
  await page.evaluate(() => { window.decline = true; });
  await button(page, 'Approve in wallet').click();
  await expect(item).toContainText('Payment declined');
  expect(claims).toBe(0);
  await button(page, 'Return to game').click();
  await expect(button(page, 'Signed in · DogeOS')).toBeVisible();
  await expect(page.locator('#canvas')).toBeFocused();
});

test('lost payment submission resumes after reconnect and ownership is rechecked', async ({ page }) => {
  const order = await review(page);
  await page.route('**/auth/shop/claim', route => route.abort(), { times: 1 });
  await button(page, 'Approve in wallet').click();
  await expect(page.getByText(/Payment submitted/)).toBeVisible();
  expect(transfers).toEqual([{
    method: 'eth_sendTransaction',
    params: [{ from: account.address, to: local.shop.recipient, chainId,
               data: order.orderId, value: '0x2386f26fc10000' }],
  }]);
  await button(page, 'Sign out').click();
  await expect(page.getByText('Signed out.', { exact: true })).toBeVisible();
  await signIn(page);
  await expect(page.getByText(/Waiting for payment confirmation/)).toBeVisible();
  await expect(button(page, 'Review purchase')).toHaveCount(0);
  local.shop.settled = true;
  await button(page, 'Check status').click();
  const unlocked = page.getByText('Unlocked in game.');
  await expect(unlocked).toBeVisible();
  local.shop.owner = false;
  await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
  await expect(page.getByText(/ownership requirement/)).toBeVisible();
  await expect(unlocked).toHaveCount(0);
  local.shop.owner = true;
  await button(page, 'Check status').click();
  await expect(unlocked).toBeVisible();
  expect(transfers).toHaveLength(1);
});

test('pending and mistyped hashes can be corrected from a fresh session without paying twice',
  async ({ page }) => {
    const order = await review(page);
    await button(page, 'Approve in wallet').click();
    await expect(page.getByText(/Waiting for payment confirmation/)).toBeVisible();
    await button(page, 'Sign out').click();
    await expect(page.getByText('Signed out.', { exact: true })).toBeVisible();
    await page.evaluate(() => localStorage.clear());
    await signIn(page);
    const field = page.getByLabel('Existing transaction hash');
    const verify = button(page, 'Verify existing payment');
    await expect(page.getByText(order.orderId)).toBeVisible();
    await expect(button(page, 'I checked and did not pay')).toHaveCount(0);
    local.shop.settled = true;
    await field.fill('0x' + 'ef'.repeat(32));
    await verify.click();
    await expect(page.getByText(/does not match this order/)).toBeVisible();
    await expect(button(page, 'Review purchase')).toHaveCount(0);
    await expect(button(page, 'Approve in wallet')).toHaveCount(0);
    await field.fill('0x' + 'ab'.repeat(32));
    await verify.click();
    await expect(page.getByText('Unlocked in game.')).toBeVisible();
    expect(transfers).toHaveLength(1);
  });

test('a quote for a different chain cannot reach the wallet', async ({ page }) => {
  await page.route('**/auth/shop/order', async route => {
    const response = await route.fetch();
    await route.fulfill({ response, json: { ...await response.json(), chainId: 1 } });
  });
  await signIn(page);
  await button(page, 'Review purchase').click();
  await expect(page.getByText(/Item status unavailable/)).toBeVisible();
  await expect(button(page, 'Approve in wallet')).toHaveCount(0);
  expect(transfers).toEqual([]);
});

test('a late approval cannot claim against a changed wallet', async ({ page }) => {
  await review(page);
  let claims = 0;
  page.on('request', req => { if (req.url().endsWith('/shop/claim')) ++claims; });
  await page.evaluate(() => {
    window.testTransfer = () => new Promise(resolve => { window.finishTransfer = resolve; });
  });
  await button(page, 'Approve in wallet').click();
  await page.waitForFunction(() => !!window.finishTransfer);
  await page.evaluate(() => window.changeAccount({ ...window.testAccount,
    address: '0x' + 'a'.repeat(40) }));
  await expect(page.getByText(/Wallet or network changed/)).toBeVisible();
  await page.evaluate(() => window.finishTransfer('0x' + 'ab'.repeat(32)));
  await expect(page.getByRole('region', { name: 'Optional item' })).toHaveCount(0);
  expect(claims).toBe(0);
});

test('a lost wallet result survives reconnect and can be verified without paying again',
  async ({ page }) => {
    const order = await review(page);
    await page.evaluate(() => {
      window.testTransfer = async rpc => {
        await window.submitTestPayment(rpc);
        throw new Error('Wallet response lost');
      };
    });
    await button(page, 'Approve in wallet').click();
    const unknown = page.getByText(/Payment status unknown/);
    await expect(unknown).toBeVisible();
    await button(page, 'Sign out').click();
    await expect(page.getByText('Signed out.', { exact: true })).toBeVisible();
    await signIn(page);
    await expect(unknown).toBeVisible();
    await expect(page.getByText(order.orderId)).toBeVisible();
    await button(page, 'Check status').click();
    await expect(button(page, 'Review purchase')).toHaveCount(0);
    await expect(button(page, 'Approve in wallet')).toHaveCount(0);
    const recover = button(page, 'Verify existing payment');
    await expect(recover).toBeDisabled();
    local.shop.settled = true;
    await page.getByLabel('Existing transaction hash').fill('0x' + 'ab'.repeat(32));
    await recover.click();
    await expect(page.getByText('Unlocked in game.')).toBeVisible();
    expect(transfers).toHaveLength(1);
  });

test('blocked storage cannot start an unrecoverable transfer', async ({ page }) => {
  await review(page);
  await page.evaluate(() => {
    Storage.prototype.setItem = () => { throw new DOMException('Blocked', 'SecurityError'); };
  });
  await button(page, 'Approve in wallet').click();
  await expect(page.getByText(/Enable browser storage/)).toBeVisible();
  expect(transfers).toEqual([]);
  await button(page, 'Return to game').click();
  await expect(page.locator('#canvas')).toBeFocused();
});
