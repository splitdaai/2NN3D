import { defineConfig } from '@playwright/test';

export default defineConfig({
  testDir: './tests',
  workers: 1,
  timeout: 45_000,
  expect: { timeout: 15_000 },
  use: {
    ignoreHTTPSErrors: true, // Disposable loopback test certificate.
    channel: process.env.CHROME_CHANNEL || 'chromium',
    launchOptions: { args: ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'] },
  },
});
