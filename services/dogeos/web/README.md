# DogeOS browser sign-in

This optional web package hosts a game and a desktop approval page on one registered
HTTPS origin. It uses the [DogeOS SDK](https://docs.dogeos.com/en/sdk/api/hooks)
for wallet selection and signing. The [game service](../README.md) verifies the proof.
Neither the default game build nor the service needs this package.

## Build

Use Node.js 24.2 or newer, npm and the Emscripten toolchain. For Rover, from the
repository root run

```sh
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release -DNN3D_ROVER_DOGEOS_WEB=ON
cmake --build build-web --target rover
cd services/dogeos/web
npm ci --ignore-scripts
export AUTH_ORIGIN=https://play.example.org
export DOGEOS_CLIENT_ID=your-public-client-id
npm run build -- ../../../examples/rover/dogeos.json ../../../build-web/examples/rover/rover.js
```

Use the public client ID for the registered origin. Everything in the web build is
public. Keep TLS keys, private tokens and signing keys out of the build. Serve the contents
of `dist/` at the origin root and forward `/auth/` to the service configured with the same
origin and game file. Serve both game paths as `text/html`, including extensionless
`/pair`. Serve `.wasm` as `application/wasm`. Use the exact paths without redirects.

The game starts without a wallet. Press Esc to release the mouse. Choose **Sign in**,
then **Connect wallet**. Use email, Google or X to sign in to your MyDoge social wallet,
or choose **Or connect a wallet** for an external wallet. The SDK handles social sign-in.
Inside the MyDoge app, choose **Connect MyDoge** to use the native wallet directly.

Check the game, origin and account before choosing **Sign message**. The wallet signs the service's
[exact challenge](https://docs.dogeos.com/en/sdk/guides/sign-in). Only a verified player
response changes the HUD to signed in. **Return to game** cancels an unfinished attempt
and focuses the existing canvas. Click the canvas to resume mouse capture. Reopen the
panel to sign out of the game. **Sign out** ends the game session and leaves the wallet
connected. In a browser, choose **Continue with wallet** to use the displayed account
or **Disconnect wallet** to pick another one without reloading. For a social wallet
the latter action is **Sign out of MyDoge** and ends the DogeOS login as well.
If the wallet disappears but sign-out is unconfirmed, the MyDoge login may still be
active. Choose **Retry MyDoge sign-out** to finish signing out, or **Connect wallet**
and then **Or connect a wallet** to use an external wallet. Using another wallet
leaves the MyDoge warning in place until sign-out succeeds.
An existing MyDoge login can reconnect a wallet, but the game still requires a fresh proof.

For desktop approval, open the configured pairing path without a query string. Enter
the code shown by your own game, choose a wallet and check the code in the wallet prompt.
After signing, compare the verified address and code, then approve or deny. The browser
receives no desktop credential. The desktop redeems approval through the
[desktop endpoints](../README.md#desktop).

## Optional purchase

With [the shop enabled](../README.md#optional-purchases), sign in on the game page and
choose **Review purchase**. Check the item, transfer amount, network, recipient, order
and confirmation requirement. Only **Approve in wallet** opens the
[DogeOS transaction prompt](https://docs.dogeos.com/en/sdk/guides/transactions).
Declining keeps the game session. Desktop pairing never asks for a payment. A desktop
player can buy on the game page with the same verified account and return to driving.

Before opening the wallet, the page saves an order marker scoped to the player,
chain and item. If storage is blocked, enable it before paying. The page retries
a submitted hash after reconnecting. If the wallet response is lost, check the wallet
history against the displayed order ID. Paste the transaction hash into **Existing
transaction hash** and choose **Verify existing payment**. While waiting for confirmation
or after a mismatch, use the same field to correct a typo or provide the new hash
after speeding up the transfer. Verification never sends money. Only clear an uncertain
marker if you have confirmed that no payment was sent. Once a hash is recorded, the
page does not offer another transfer while waiting or after a mismatch. If you cannot
find a payment for this order, contact the merchant. A fresh sign-in on either target
can finish verification without another transfer.

## Use with another game

- Link `nn3d_dogeos_web` in the Emscripten build. Bind, poll and detach the
  [C session](../../../src/dogeos/README.md#browser-host) on the game thread.
- Pass the game's JSON file and its Emscripten classic script to the build command.
  Keep the matching `.wasm` and optional `.data` beside the script. Use a separate
  output directory (optional third argument). The page owns `Module` and `#canvas`.
  The game keeps its four callbacks. Reserve `app.js`, `app.css` and `/auth/` for the host.
- The default network is [Chikyū](https://docs.dogeos.com/en/sdk/guides/networks).
  For a different EVM network, include its public SDK chain object as `network` in the
  game file, with `network.id` equal to the numeric `chainId`.
- Treat the HUD as display data. The service must authorize each protected action.
  Only one sign-in is active per game cookie. Use one tab at a time. Changing account
  or network ends the attempt. The page checks the session on return to the tab and
  every 30 seconds. A 401 or a different session ends sign-in. A dropped connection,
  rate limit or server outage leaves the session in place until the next check or
  the original expiry. Closing the page requests logout on a best-effort basis.

## Browser checks

From this directory, after the optional Rover build and web install above, run

```sh
npm ci --prefix .. --ignore-scripts
npx playwright install chromium --no-shell
npm test
```

Set `GAME_SCRIPT` if the optional Rover build is elsewhere. Set `MATCH_SERVER` to
the path of [nn3d_match_server](../README.md#match-passes) to include the browser
WSS admission and logout test. Tests use disposable
loopback TLS certificates. Tests open the published SDK chooser on both pages with
external traffic blocked. The other tests bundle a simulated wallet, use a temporary local
signer and exercise the real service. The production command has no fixture option.
The shop tests use a local wallet response and simulated settlement. They exercise
approval, rejection, recovery and ownership changes without a funded account.

For an optional Sandbox check, register the HTTPS origin and use its Sandbox client ID.
For local HTTPS, add the exact origin (for example `https://localhost:8443`) under
**Application origins**. The automatic localhost exception covers HTTP.
Open the game in a regular browser and in MyDoge with a test account on the configured
chain. No transfer or funded account is needed.

1. In a regular browser, choose email, Google or X and sign in to MyDoge. Decline the
   message once and return to driving. Retry and sign the message. Check that the HUD
   changes from linked to signed in only after verification.
2. Choose **Sign out**. Check that the game session ends and the wallet stays connected.
   Choose **Sign out of MyDoge**, then **Connect wallet**. Check that you can choose
   another wallet without reloading the game.
3. In MyDoge's browser, use **Connect MyDoge**. Switch accounts after signing in and
   confirm the game session ends.
4. For pairing, start a fresh desktop attempt, enter the code on the approval page
   and check that redemption requires explicit approval.
