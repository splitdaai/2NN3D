import { expect, test } from '@playwright/test';
import { generatePrivateKey, privateKeyToAccount } from 'viem/accounts';
import { game, site } from './site.mjs';

const account = privateKeyToAccount(generatePrivateKey());
const identity = { address: account.address, chainId: '0x' + game.chainId.toString(16),
                   chainType: 'evm' };
const button = (page, name) => page.getByRole('button', { name, exact: true });
let local;

// Separate servers give each test its own cookie jar and address budget.
test.afterEach(async () => { await local?.close(); });
test.beforeEach(async ({ page }) => {
  local = await site(true);
  await page.exposeFunction('signTestMessage', message => account.signMessage({ message }));
  await page.addInitScript(value => { window.testAccount = value; }, identity);
});

test('join over WSS redeems once and sign-out closes the peer', async ({ page }) => {
  test.skip(!process.env.MATCH_SERVER, 'Set MATCH_SERVER to the native match executable');
  const match = await local.startMatch(process.env.MATCH_SERVER);
  await page.goto(local.origin + game.webPath + '?quality=low&join=1');
  await button(page, 'Sign in · DogeOS').click();
  await link(page);
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
  await expect.poll(() => local.redemptions).toEqual([200]);
  await expect.poll(() => match.peers.size).toBe(1);
  await button(page, 'Sign out').click();
  await expect.poll(() => match.peers.size).toBe(0);
  expect(local.redemptions).toEqual([200]);
});

async function open(page) {
  await page.goto(local.origin + game.webPath + '?quality=low');
  await button(page, 'Sign in · DogeOS').click();
}

async function link(page) {
  await button(page, 'Connect wallet').or(button(page, 'Continue with wallet')).click();
  await expect(button(page, 'Sign message')).toBeVisible();
  await expect(page.locator('#panel code')).toHaveText(account.address);
  await expect(button(page, 'Sign out')).toHaveCount(0);
}

async function signIn(page, { clockOffsetMs } = {}) {
  await open(page);
  if (clockOffsetMs !== undefined) {
    // Start the real Wasm host first. Keep Playwright's synthetic animation frames
    // from driving the software renderer while advancing the wallet timers.
    await page.evaluate(() => window.Module.pauseMainLoop());
    await page.clock.install({ time: new Date(Date.now() + clockOffsetMs) });
  }
  await link(page);
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
}

for (const path of [game.webPath, game.pairPath]) {
  test('SDK offers MyDoge social and external wallets on ' + path, async ({ page }) => {
    const sdk = await site(false);
    try {
      let challenges = 0;
      page.on('request', req => { if (req.url().endsWith('/auth/challenge')) ++challenges; });
      await page.route('**/*', route => route.request().url().startsWith(sdk.origin + '/')
        ? route.continue() : route.abort());
      await page.goto(sdk.origin + path + '?quality=low');
      if (path === game.webPath) {
        await button(page, 'Sign in · DogeOS').click();
      } else {
        await expect(button(page, 'Connect wallet')).toBeDisabled();
        await page.getByRole('textbox').fill('ABCDE-FG234');
      }
      await button(page, 'Connect wallet').click();
      const dialog = page.getByRole('dialog');
      await expect(dialog.getByRole('textbox', { name: 'Email address' })).toBeVisible();
      for (const name of ['Google', 'X']) await expect(button(dialog, name)).toBeVisible();
      await button(dialog, 'Close').click();
      await expect(page.getByText('Wallet request declined.')).toBeVisible();
      await button(page, 'Connect wallet').click();
      await dialog.getByRole('link', { name: 'Or connect a wallet' }).click();
      await expect(dialog.getByText('All wallets', { exact: true })).toBeVisible();
      expect(challenges).toBe(0);
    } finally {
      await sdk.close();
    }
  });
}

test('MyDoge byte signature, verified session, same canvas and explicit return', async ({ page }) => {
  await page.addInitScript(() => { window.nativeHost = true; });
  await page.goto(local.origin + game.webPath + '?quality=low');
  const entry = button(page, 'Sign in · DogeOS');
  await expect(entry).toBeVisible();
  const canvas = page.locator('#canvas');
  const original = await canvas.elementHandle();
  await canvas.click();
  await expect.poll(() => page.evaluate(() => !!document.pointerLockElement)).toBe(true);
  // Keyboard activation remains possible even while the cursor belongs to the game.
  await entry.focus();
  await page.keyboard.press('Enter');
  await expect.poll(() => page.evaluate(() => !!document.pointerLockElement)).toBe(false);
  await button(page, 'Connect MyDoge').click();
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
  const cookies = await page.context().cookies();
  expect(cookies.some(cookie => cookie.httpOnly && cookie.secure)).toBe(true);
  await button(page, 'Return to game').click();
  await expect(canvas).toBeFocused();
  expect(await page.evaluate(() => !!document.pointerLockElement)).toBe(false);
  expect(await original.evaluate(node => node === document.querySelector('canvas'))).toBe(true);
  await button(page, 'Signed in · DogeOS').click();
  const session = page.waitForResponse('**/auth/session');
  await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
  expect((await session).ok()).toBe(true);
  await button(page, 'Sign out').click();
  await expect(page.getByText('Signed out.', { exact: true })).toBeVisible();
  expect(await page.context().cookies()).toEqual([]);
  await expect(button(page, 'Disconnect wallet')).toHaveCount(0);
  await expect(button(page, 'Connect MyDoge')).toBeVisible();
});

test('game logout leaves MyDoge connected until the player switches wallets', async ({ page }) => {
  const other = privateKeyToAccount(generatePrivateKey());
  await page.exposeFunction('signOther', message => other.signMessage({ message }));
  await open(page);
  const canvas = await page.locator('#canvas').elementHandle();
  await page.evaluate(() => { window.testAccount.embedded = true; });
  await link(page);
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
  await expect(button(page, 'Sign out of MyDoge')).toHaveCount(0);
  await button(page, 'Sign out').click();
  await expect(button(page, 'Continue with wallet')).toBeVisible();
  await expect(page.locator('#panel code')).toHaveText(account.address);
  await page.evaluate(() => { window.failLogout = true; });
  await button(page, 'Sign out of MyDoge').click();
  await expect(page.locator('#panel code')).toHaveCount(0);
  await expect(page.getByText(/MyDoge sign-out was not confirmed/)).toBeVisible();
  const retry = button(page, 'Retry MyDoge sign-out');
  await retry.click();
  await expect(retry).toBeVisible();
  expect(await page.evaluate(() => window.logoutAttempts)).toBe(2);
  await page.evaluate(() => { window.failLogout = false; });
  await retry.click();
  await expect(retry).toHaveCount(0);
  await expect(button(page, 'Connect wallet')).toBeVisible();
  expect(await page.evaluate(() => window.logoutAttempts)).toBe(3);
  await page.evaluate(address => {
    window.testAccount = { ...window.testAccount, address, embedded: false };
    window.signTestMessage = window.signOther;
  }, other.address);
  await button(page, 'Connect wallet').click();
  await expect(page.locator('#panel code')).toHaveText(other.address);
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
  await button(page, 'Sign out').click();
  await button(page, 'Disconnect wallet').click();
  await expect(button(page, 'Connect wallet')).toBeVisible();
  expect(await page.evaluate(() => window.logoutAttempts)).toBe(3);
  expect(await canvas.evaluate(node => node === document.querySelector('canvas'))).toBe(true);
});

test('an external wallet can sign in while MyDoge sign-out is unconfirmed', async ({ page }) => {
  const other = privateKeyToAccount(generatePrivateKey());
  await page.exposeFunction('signOther', message => other.signMessage({ message }));
  await open(page);
  await expect(button(page, 'Connect wallet')).toBeVisible();
  await page.evaluate(address => {
    window.changeAccount({ ...window.testAccount, embedded: true });
    window.testAccount = { ...window.testAccount, address, embedded: false };
    window.signTestMessage = window.signOther;
    window.failLogout = true;
    window.blocked = true;
  }, other.address);
  await button(page, 'Sign out of MyDoge').click();
  const warning = page.getByText(/MyDoge sign-out was not confirmed/);
  const retry = button(page, 'Retry MyDoge sign-out');
  await expect(warning).toBeVisible();
  await expect(retry).toBeVisible();
  await button(page, 'Connect wallet').click();
  await expect(page.getByText(/Allow pop-ups/)).toBeVisible();
  await expect(warning).toBeVisible();
  await expect(retry).toBeVisible();
  await page.evaluate(() => { window.blocked = false; });
  await button(page, 'Connect wallet').click();
  await expect(page.locator('#panel code')).toHaveText(other.address);
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
  await button(page, 'Sign out').click();
  await button(page, 'Disconnect wallet').click();
  await expect(warning).toBeVisible();
  await expect(retry).toBeVisible();
  expect(await page.evaluate(() => window.logoutAttempts)).toBe(1);
});

test('a slow wallet login leaves the server challenge deadline intact', async ({ page }) => {
  await open(page);
  await page.evaluate(() => { window.Module.pauseMainLoop(); window.delayConnect = true; });
  await page.clock.install();
  await button(page, 'Connect wallet').click();
  await page.waitForFunction(() => !!window.finishConnect);
  // Expire the two-minute challenge well before the five-minute connect limit.
  await page.clock.fastForward(60_000);
  await page.evaluate(() => window.finishConnect());
  await expect(button(page, 'Sign message')).toBeVisible();
  await page.clock.fastForward(90_000);
  await expect(button(page, 'Sign message')).toBeVisible();
  await page.clock.fastForward(31_000);
  await expect(page.getByText(/Sign-in expired/)).toBeVisible();
});

test('an unreachable service cannot confirm logout', async ({ page }) => {
  await open(page);
  await link(page);
  await button(page, 'Sign message').click();
  await page.route('**/auth/logout', route => route.abort());
  await button(page, 'Sign out').click();
  await expect(page.getByText(/Server logout unconfirmed/)).toBeVisible();
});

test('popup blocked, wrong network and rejected signature never verify', async ({ page }) => {
  let proofs = 0;
  page.on('request', req => { if (req.url().endsWith('/verify')) ++proofs; });
  await open(page);
  await page.evaluate(() => { window.blocked = true; });
  await button(page, 'Connect wallet').click();
  await expect(page.getByText(/Allow pop-ups/)).toBeVisible();
  await page.evaluate(() => { window.blocked = false; window.testAccount.chainId = '0x1'; });
  await button(page, 'Connect wallet').click();
  await expect(page.getByText(/Connect an EVM/)).toBeVisible();
  await page.evaluate(value => { window.testAccount = value; window.rejectSign = true; }, identity);
  await link(page);
  await button(page, 'Sign message').click();
  await expect(page.getByText(/request declined/)).toBeVisible();
  expect(proofs).toBe(0);
});

test('late signature after cancellation cannot affect a new request', async ({ page }) => {
  let proofs = 0;
  page.on('request', req => { if (req.url().endsWith('/verify')) ++proofs; });
  await open(page);
  await link(page);
  await page.evaluate(() => { window.delaySign = true; });
  await button(page, 'Sign message').click();
  await page.waitForFunction(() => !!window.finishSign);
  await button(page, 'Cancel').click();
  await link(page);
  await page.evaluate(() => { window.finishSign(); window.delaySign = false; });
  await button(page, 'Sign message').click();
  await expect(page.getByText('Player verified')).toBeVisible();
  expect(proofs).toBe(1);
});

test('provider remount and game teardown discard pending signatures', async ({ page }) => {
  let proofs = 0;
  page.on('request', req => { if (req.url().endsWith('/verify')) ++proofs; });
  await open(page);
  await page.evaluate(() => { window.delaySign = true; });
  for (const operation of ['remount', 'detach']) {
    await link(page);
    await button(page, 'Sign message').click();
    await page.waitForFunction(() => !!window.finishSign);
    const logout = page.waitForResponse('**/auth/logout');
    await page.evaluate(op => op === 'remount' ? window.remount() : window.Module.dogeos.detach(),
                        operation);
    expect((await logout).ok()).toBe(true);
    await page.evaluate(() => { window.finishSign(); delete window.finishSign; });
  }
  await expect(page.locator('#panel')).toHaveCount(0);
  expect(proofs).toBe(0);
});

test('switch while verifying discards the reply and revokes its cookie', async ({ page }) => {
  const release = Promise.withResolvers();
  const verified = Promise.withResolvers();
  await page.route('**/auth/verify', async route => {
    const response = await route.fetch();
    verified.resolve(response.ok());
    await release.promise;
    await route.fulfill({ response });
  });
  await open(page);
  await link(page);
  await button(page, 'Sign message').click();
  expect(await verified.promise).toBe(true);
  await page.evaluate(() => window.changeAccount({ ...window.testAccount,
    address: '0x' + 'a'.repeat(40) }));
  await expect(page.getByText(/Wallet or network changed/)).toBeVisible();
  const logout = page.waitForResponse('**/auth/logout');
  release.resolve();
  expect((await logout).ok()).toBe(true);
  await expect(button(page, 'Sign out')).toHaveCount(0);
  expect(await page.context().cookies()).toEqual([]);
});

for (const action of ['change network', 'return to game']) {
  test(action + ' cancels a pending signature', async ({ page }) => {
    let proofs = 0;
    page.on('request', req => { if (req.url().endsWith('/verify')) ++proofs; });
    await open(page);
    await link(page);
    await page.evaluate(() => { window.delaySign = true; });
    await button(page, 'Sign message').click();
    await page.waitForFunction(() => !!window.finishSign);
    const logout = page.waitForResponse('**/auth/logout');
    if (action === 'change network') {
      await page.evaluate(() => window.changeAccount({ ...window.testAccount, chainId: '0x1' }));
      await expect(page.getByText(/Wallet or network changed/)).toBeVisible();
    } else {
      await button(page, 'Return to game').click();
      await button(page, 'Sign in · DogeOS').click();
      await expect(page.getByText('Sign-in cancelled.')).toBeVisible();
    }
    expect((await logout).ok()).toBe(true);
    await page.evaluate(() => window.finishSign());
    await link(page);
    expect(proofs).toBe(0);
  });
}

for (const failure of ['network', 429, 503]) {
  test('a ' + failure + ' failure keeps the session through the next poll', async ({ page }) => {
    await signIn(page, { clockOffsetMs: 0 });
    let logouts = 0;
    page.on('request', req => { if (req.url().endsWith('/logout')) ++logouts; });
    await page.route('**/auth/session', route => {
      if (failure === 'network') return route.abort();
      const error = failure === 429 ? 'slow_down' : 'busy';
      return route.fulfill({ status: failure, json: { error } });
    }, { times: 1 });
    const first = page.waitForEvent(failure === 'network' ? 'requestfailed' : 'requestfinished',
      req => req.url().endsWith('/auth/session'));
    await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
    await first;
    const pollMs = 30_000;
    const next = page.waitForResponse('**/auth/session', { timeout: 5_000 });
    await page.clock.fastForward(pollMs);
    expect((await next).status()).toBe(200);
    await expect(page.getByText('Player verified')).toBeVisible();
    expect(logouts).toBe(0);
    // The successful poll must not restart the one-hour countdown.
    await page.clock.fastForward(3_601_000 - pollMs);
    await expect(page.getByText(/Sign-in expired/)).toBeVisible();
  });
}

for (const failure of ['401', 'different player']) {
  test('a session check ends sign-in on ' + failure, async ({ page }) => {
    await signIn(page);
    if (failure === '401') {
      await page.context().clearCookies();
    } else {
      await page.route('**/auth/session', async route => {
        const response = await route.fetch();
        await route.fulfill({ response, json: { ...await response.json(), playerId: 'other' } });
      });
    }
    const check = page.waitForResponse('**/auth/session');
    const logout = page.waitForResponse('**/auth/logout');
    await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
    expect((await check).status()).toBe(failure === '401' ? 401 : 200);
    await expect(page.getByText(/Session ended/)).toBeVisible();
    expect((await logout).ok()).toBe(true);
    await expect(button(page, 'Sign out')).toHaveCount(0);
  });
}

test('a clock three minutes fast still allows sign-in', async ({ page }) => {
  await signIn(page, { clockOffsetMs: 180_000 });
});

test('a signed-in session expires while the panel is closed', async ({ page }) => {
  await signIn(page);
  await button(page, 'Return to game').click();
  await expect(button(page, 'Signed in · DogeOS')).toBeVisible();
  // Simulate returning to a tab that slept past the server's one-hour deadline.
  await page.clock.setFixedTime(new Date(Date.now() + 3_601_000));
  await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
  await button(page, 'Sign in · DogeOS').click();
  await expect(page.getByText(/Sign-in expired/)).toBeVisible();
});

for (const approve of [true, false]) {
  test('desktop requires an explicit ' + (approve ? 'approval' : 'denial'), async ({ page, request }) => {
    const start = await request.post(local.origin + '/auth/desktop/start', { data: {} });
    expect(start.ok()).toBe(true);
    const { code, deviceCode, interval } = await start.json();
    const earliest = Date.now() + interval * 1000;
    await page.setViewportSize({ width: 375, height: 700 });
    await page.goto(local.origin + game.pairPath);
    await expect(button(page, 'Connect wallet')).toBeDisabled();
    await page.getByRole('textbox').fill(code.toLowerCase().replace('-', ' '));
    await link(page);
    await button(page, 'Sign message').click();
    await expect(page.locator('output')).toHaveText(code);
    await expect(page.getByText(/your own device/)).toBeVisible();
    await button(page, approve ? 'Approve desktop' : 'Deny').click();
    await expect(page.getByText(approve ? /Approved\./ : /Access denied/)).toBeVisible();
    await new Promise(resolve => setTimeout(resolve, earliest - Date.now()));
    const result = await request.post(local.origin + '/auth/desktop/redeem',
      { data: {}, headers: { Authorization: 'Bearer ' + deviceCode } });
    expect(result.status()).toBe(approve ? 200 : 403);
    if (approve) expect((await result.json()).address.toLowerCase()).toBe(account.address.toLowerCase());
  });
}
