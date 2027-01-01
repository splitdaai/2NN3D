# DogeOS game sign-in service

This optional HTTPS service verifies [DogeOS wallet challenges](https://docs.dogeos.com/en/sdk/guides/sign-in)
for browser and desktop games. It uses viem to generate [SIWE](https://eips.ethereum.org/EIPS/eip-4361)
messages and verify ERC-191 signatures locally. It supports EVM externally owned accounts on
one configured chain per game. Contract accounts are unsupported.

The service owns challenges and authorizes sessions. The [shared web page](web/README.md)
owns the SDK and wallet UI. The native adapter owns its private code and bearer token. Only
the display code, account, chain, verified player ID and optional cosmetic ID belong in
[game events](../../src/dogeos/README.md).
A local event cannot authorize protected actions. The engine and its offline fixture run
independently of this service.

## Run and configure

From this directory, use Node.js 24.2 or newer, npm and OpenSSL 3.

```sh
npm ci --ignore-scripts
npm test
```

The tests run on loopback with temporary certificates and local signing fixtures. They need
no SDK account, RPC endpoint or funds. Keep development certificates and keys outside the
checkout. To start a listener with a game configuration, run

```sh
export AUTH_ORIGIN=https://localhost:8443
export AUTH_CERT=/absolute/path/to/localhost-cert.pem
export AUTH_KEY=/absolute/path/to/localhost-key.pem
npm start -- /absolute/path/to/game.json
```

The JSON file supplies game policy. Choose a unique stable ID. Changing it changes both
the cookie name and all player IDs.

```json
{
  "id": "orbit",
  "name": "Orbit",
  "chainId": 6281971,
  "webPath": "/orbit.html",
  "pairPath": "/pair"
}
```

- `id` begins with a lowercase letter and contains up to 63 lowercase ASCII letters,
  digits or hyphens. `name` is the display name in both signing statements. Use up to
  64 ASCII letters, digits, spaces, periods, underscores or hyphens, starting with a
  letter or digit.
- `chainId` is a positive 32-bit integer. `webPath` and `pairPath` are distinct,
  origin-relative paths starting with `/`, without dot segments, query strings or fragments.
- `AUTH_ORIGIN` is the canonical public HTTPS origin, including a non-default port,
  without a trailing slash. The listener binds to `127.0.0.1` on `AUTH_PORT` (default 8443).
  To embed it, import `createAuthServer` from `server.mjs`, pass
  `{ game, origin, key, cert, trustedProxy }` and call `listen` on the returned HTTPS server.
  `game` is the parsed JSON and `key` and `cert` are TLS material.

For a Sandbox client, register the origin with DogeOS. Serve the game and approval UI at the
configured paths on that origin. Route only `/auth/` to this service over verified TLS.
Preserve the external Host and Origin headers. Disable logging of bodies, cookies,
Set-Cookie and Authorization throughout the route.

### Proxy and budgets

By default the service counts requests by socket peer and ignores all forwarding headers.
For a local reverse proxy set **both** `AUTH_TRUSTED_PROXY=127.0.0.1` and
`AUTH_CLIENT_IP_HEADER=X-Real-IP`, or pass `trustedProxy: { address: '127.0.0.1', header: 'X-Real-IP' }`
to the factory. Use this only when the proxy exclusively controls connections from that
address. Configure it to **overwrite** the selected header with the observed client IP.
Supply one IPv4 or IPv6 literal. Missing, repeated or comma-separated values from that
peer fail address checks. Other peers always use the socket address. The service refuses to
start if the proxy is an IPv6 link-local address (`fe80::/10`), because a different host can
hold the same address on each network link. See
[MDN’s forwarding header guidance](https://developer.mozilla.org/en-US/docs/Web/HTTP/Reference/Headers/X-Forwarded-For#security_and_privacy_concerns).

Each IPv4 address or IPv6 /64 network gets 60 requests in a 60-second window, including up
to 10 starts across `/auth/challenge` and `/auth/desktop/start`. An IPv4-mapped address such as
`::ffff:192.0.2.5` counts as its IPv4 address, also when matching the trusted proxy. Host,
Origin and credential header checks run first. Known pairings poll on their own 5-second
interval. Valid logout, denial and cancellation requests bypass the address budget.
On `/auth/match/redeem` only, a configured match server key also bypasses this budget
so joins from one server do not exhaust a shared player limit. Redemption still requires
the key for the named match and a live pass for it. Missing, malformed and unknown
server keys count against the address limit. Limit incoming WSS connections per client
at the proxy before players share the server address.

There are separate limits of 4096 address budgets, 4096 pairings and 4096 tickets
(challenges, pending reviews and sessions combined). State lives in one process and opaque
credentials are indexed by digest. Restarting revokes everything. Replicas require shared
atomic storage and rate limits.

## Wire format

All routes use HTTPS POST with an uncompressed UTF-8 `application/json` object of up to
4096 bytes. Use `{}` for an empty body. Keep secrets and signatures out of URLs. Responses
are non-cacheable JSON. `expiresAt` is Unix time in milliseconds. `interval` and
`Retry-After` are seconds. Success returns 200 except for pending polls.

Replies with `expiresAt` also include `expiresInMs`, the remaining lifetime when
the service sends the reply. Use a monotonic clock to count down that duration.
The service enforces the original deadline even if the device clock is wrong.

**Account** below means the top-level fields `address` (nonzero EVM address) and `chainId`
(JSON number). **Player** means Account plus `playerId` and `expiresAt`. The public,
linkable player ID is the unpadded base64url SHA-256 digest of the UTF-8 string
`id + ":" + address.toLowerCase()`. Sessions expire one hour after issuance.

### Browser and SDK

Use a same-origin request with the exact configured Origin and browser cookie jar.
The `__Host-<id>` cookie is Secure, HttpOnly, SameSite=Strict and Path=/.
A successful new challenge replaces the current attempt or web session, including across
tabs. Serialize requests. On disconnect or account change, stop, call logout and discard
the old UI state. Re-read the connected address and chain after every wallet or network wait.

| Route | JSON fields | Result |
| --- | --- | --- |
| `/auth/challenge` | Account, optional `code` for desktop | `message`, `expiresAt` and a new challenge cookie |
| `/auth/verify` | Account, `message`, `signature` | Web sign-in returns Player and rotates the cookie. Desktop returns Account, `code` and `expiresAt` for review and keeps the challenge cookie. |
| `/auth/session` | Account | Player |
| `/auth/logout` | none | `{}` and a cleared cookie. Revokes a web session or pending attempt. |
| `/auth/approve` | Account, `code` | `{"status":"approved"}` and a cleared cookie |
| `/auth/deny` | `code` | `{"status":"denied"}` and a cleared cookie |

The [SDK account hook](https://docs.dogeos.com/en/sdk/api/hooks) exposes a hexadecimal
EVM chain ID string. Convert it before **every** Account request. For example,
`Number("0x5fdaf3")` is `6281971` on [Chikyū](https://docs.dogeos.com/en/developers/developer-quickstart).
Verify that the connected EVM chain matches the game. Reject missing values.
Sign the exact server-issued `message` and send that same string to `/auth/verify`.
Convert a byte result to a 65-byte hex signature. For example, with viem and the
connected SDK account, use

```js
import { bytesToHex } from 'viem';

const chainId = Number(connected.chainId);
if (chainId !== game.chainId) throw new Error('Wrong network');
const signed = await connected.signMessage({ message });
const signature = signed instanceof Uint8Array ? bytesToHex(signed) : signed;
if (!/^0x[0-9a-fA-F]{130}$/.test(signature)) throw new Error('Invalid signature');
```

The signature covers a one-use nonce, account, chain, authority, URI, purpose and expiry.
Only the initiating cookie can complete a challenge. Missing, malformed or mismatched
account fields on `/auth/session` **revoke** a live session. On `/auth/approve` with a
matching code they **deny** the pairing. A 401 can leave an invalid cookie in the browser.
Logout clears it. Keep credentials out of JavaScript and Wasm.

### Desktop

The [native adapter](../../src/dogeos/README.md#desktop-host) follows the
[two-code pairing pattern](https://www.rfc-editor.org/rfc/rfc8628.html).
Native requests omit Origin, Sec-Fetch-Site and cookies. Verify the TLS certificate and
hostname, disable redirects and send `Authorization: Bearer <value>` after start.
All native bodies are `{}`.

| Route | Bearer credential | Result |
| --- | --- | --- |
| `/auth/desktop/start` | none | `code`, `deviceCode`, `expiresAt`, `interval` |
| `/auth/desktop/redeem` | private `deviceCode` | 202 `{"status":"pending"}` with `Retry-After`, or 200 Player and a new `token` once |
| `/auth/desktop/cancel` | private `deviceCode` | `{}`. Invalidates the pairing, including an unredeemed approval and its browser attempt. |
| `/auth/desktop/session` | session `token` | Player |
| `/auth/desktop/logout` | session `token` | `{}`. Revokes this session. |

1. Show only `code`. Open the configured approval page without a query string. The player
   enters two five-character groups separated by one hyphen, such as `ABC23-DEF45`.
   The alphabet is `ABCDEFGHJKLMNPQRSTUVWXYZ23456789`. The page must submit the exact
   code. Normalize case, whitespace and hyphen placement in the UI before submission.
   The server compares literally. A typo returns 410 and counts as a start.
2. The browser claims the code with `/auth/challenge` and submits proof to `/auth/verify`.
   Check the code in the wallet prompt. Claiming is single-use, even after a reload by
   the same browser. A second claim gets 410. Start a fresh pairing if the page lost state.
3. Show the game name, verified account and code. Warn against approving someone else's
   code. Only on explicit confirmation call `/auth/approve`. The browser can use
   `/auth/deny` before or after signing. Proof alone grants neither client a session.
4. The desktop waits at least `interval` (5 seconds) before and between polls. Retry
   temporary failures up to the pairing deadline, respecting `Retry-After` and
   [backing off after timeouts](https://www.rfc-editor.org/rfc/rfc8628.html#section-3.5).
   Approval allows one redemption. A lost success returns 410 on retry. Start again then.
   Erase the private code on every terminal outcome.

A pairing lasts at most five minutes. A claimed browser challenge, including approval
review, expires after two minutes or at the pairing deadline, whichever comes first.
Abandoning it expires the whole pairing (410). Approval leaves the original five-minute
deadline for redemption. Refusal, invalid proof, browser logout, an account mismatch at
approval or a replacement challenge in the claiming browser all yield 403 `denied` on
the next eligible poll before expiry. That poll consumes the denial.

### Optional purchases

A game can offer one non-consumable item independently of match admission.
Leave `AUTH_SHOP_CONFIG` unset for ordinary sign-in. To enable the Trail badge,
use [Rover's game file](../../examples/rover/dogeos.json), set `AUTH_SHOP_DATABASE` to
a private, persistent SQLite file and set `AUTH_SHOP_CONFIG` to a separate server-only
JSON file. Replace the placeholders with your own testnet settings before starting the service.

```json
{
  "itemId": "trail-badge",
  "name": "Trail badge",
  "chainId": 6281971,
  "rpcUrl": "https://rpc.testnet.dogeos.com/",
  "recipient": "<merchant EVM address>",
  "valueWei": "10000000000000000",
  "confirmations": 3
}
```

Use an address that accepts native DOGE with data. The sample price is 0.01 DOGE plus
network fees. Set the price as a positive decimal string in wei. The item ID must match
the game file and use 1–32 lowercase ASCII letters, digits or hyphens starting with a letter.
The chain must match the game. Use a trusted HTTPS RPC for that chain. The server has
no signing key. To also require current ownership of a specific ERC-721, add
`"token": {"contract": "<contract address>", "tokenId": "7"}` to the private policy.
The service reads `ownerOf` for the verified account before offering or granting the item
and on subsequent access checks. Transferring the token suspends access without deleting
the payment. Only the original buyer can regain access by meeting the requirement again.

Keep the database outside the web root, restrict file permissions and back it up.
Each database belongs to one game and item policy. Restarting preserves open orders,
submitted hashes and purchases. Policy changes require an explicit migration. Never
discard pending payments or issue a fresh database to change a price in place.
Sign-in sessions are still process-local. Sign in again after restarting.

The web verification response advertises `shopItem` when enabled. Each route below
requires the verified web cookie, the matching Account and `itemId`. Reject extra fields.

| POST route | Additional input | Effect |
| --- | --- | --- |
| `/auth/shop/item` | None | Check ownership and resume any pending settlement |
| `/auth/shop/order` | None | Create or reuse a quote for the signed player |
| `/auth/shop/claim` | `orderId`, `hash` | Record the submitted transaction and check it on the configured RPC |

Responses include the account, item ID, name, action, recipient, price in `valueWei`,
confirmation count, status and any existing `orderId`. Only `ready` can be reviewed for
payment. The [wallet page](web/README.md#optional-purchase) shows these fields and asks for
a separate approval. The only action is a native transfer with the 32-byte order ID as
transaction data. Keep the wallet request and transaction hash out of gameplay.

A hash alone leaves the order `pending`. The service checks chain, sender, recipient,
amount, order data, successful receipt, transaction inclusion in the canonical block
and the configured confirmation count including the containing block. The unique paid
row is the grant. Identical claims return the original result. Only a confirmed revert
of the matching transfer gives `failed`, allowing a fresh order on explicit review.
RPC errors leave the record intact. A missing receipt can stay `pending` indefinitely.
An unrelated confirmed transaction gives `mismatch` and leaves the same order open.
While waiting or after a mismatch, the same signed-in player can submit a corrected
or replacement hash for that order. Late replies for a superseded hash cannot finalize
it. If a transfer was dropped and no replacement is available, reconcile it with the
merchant before attempting another payment.

Only `owned` authorizes use. `available` indicates no active order and `ineligible`
indicates an unmet requirement. Desktop redemption and session checks can finish a
previous web submission and include `itemId` only while authorized. An inconclusive
desktop lookup hides the item and leaves sign-in usable. The HUD is display state.
For any protected action check the entitlement again on the service.

### Match passes

Set `AUTH_MATCH_KEYS` on the auth service to a JSON object mapping each match name
to a different secret. The factory accepts the same object as `matchKeys`. Omitting
it disables issuance. Use 1–48 ASCII letters, digits, underscores or hyphens for
names. Generate each secret from 32 random bytes encoded as unpadded base64url
(43 characters). Provide secrets through the server's private environment. Keep
them out of client settings, command arguments, version control and logs.

Build the optional POSIX match server from the repository root. It uses libcurl
7.87+ with HTTPS and asynchronous DNS, json-c 0.15+ and OpenSSL libcrypto.
On Ubuntu install `libcurl4-openssl-dev libjson-c-dev libssl-dev`. On macOS
use system libcurl and `brew install json-c openssl@3`.

```sh
cmake -S . -B build/match -DNN3D_HEADLESS=ON -DNN3D_DOGEOS_MATCH_SERVER=ON
cmake --build build/match --target nn3d_match_server
./build/match/nn3d_match_server
```

Give this process the same `AUTH_ORIGIN`, one `MATCH_ID` and only its corresponding
`MATCH_KEY`. Set `MATCH_PORT` to a private listener port or omit it for an ephemeral
port. The server prints the bound port at startup. It connects to the HTTPS service
using system trust or a PEM bundle specified by `MATCH_CA_FILE`.

Terminate WSS on the sign-in site's TLS proxy. Forward WebSocket upgrades at `/`
to that port on `127.0.0.1`, preserving Origin and the required WebSocket headers.
Strip cookies and Authorization on this hop. Keep the listener private on the same
trusted host because the pass crosses this hop in plaintext. Limit connections at
the proxy and disable frame and body logging. Keep normal HTTPS requests for
`/auth/` on the auth service. The [test proxy](../../tests/net/match-server.mjs)
shows the split.

| POST route | Credential | JSON body | Success |
| --- | --- | --- | --- |
| `/auth/pass` | Browser cookie and same Origin | `match`, `playerId` | `pass`, `expiresAt`, `expiresInMs` |
| `/auth/desktop/pass` | Desktop session bearer | `match`, `playerId` | Same as browser |
| `/auth/match/redeem` | Match server bearer | `match`, `pass` | `playerId` |

The service derives identity from the verified session. A different expected
`playerId` fails with `401 account_changed`. Each session can have one outstanding
pass. A new one replaces it. It expires after 30 seconds or at session expiry,
whichever comes first. Logout revokes unused passes. The server redeems once,
without browser headers, and binds the result to the admitting connection. A
disconnect requires fresh admission. Redeemed passes grant no session access.

## Errors

Read both HTTP status and the exact `error` string, for example `{"error":"denied"}`.
Route names below omit the `/auth/` prefix. Browser and desktop session routes are distinct.

| HTTP | `error` | Routes | Meaning |
| --- | --- | --- | --- |
| 400 | `invalid_order` / `invalid_payment` | Shop | Extra fields or malformed order or transaction identifier |
| 401 | `unauthorized` / `account_changed` | Shop | No active web session or mismatched account |
| 404 | `unknown_item` | Shop | Item outside this game's catalog |
| 409 | `order_conflict` | Shop | Wrong account, replaced order or a different hash on a finalized order |
| 503 | `shop_unavailable` | Shop | Ownership or settlement could not be verified. Retry the status check |
| 400 | `bad_cookie` | Browser | Malformed or repeated game cookie |
| 400 | `bad_json` | All | Invalid UTF-8, JSON or non-object body |
| 400 | `invalid_account` | `challenge` | Missing or invalid address or wrong chain |
| 400 | `invalid_client_ip` | Address-limited routes | The configured proxy omitted or supplied an invalid client IP |
| 401 | `unauthorized` | `verify`, `approve`, `session`, desktop except `start`, any browser route given a desktop session | Credential missing, expired, already used or of the wrong type |
| 401 | `invalid_proof` | `verify` | Account, message or signature check failed. The challenge is consumed. |
| 401 | `account_changed` | `session`, `approve` | Invalid or changed Account. The session or approval is revoked. |
| 403 | `denied` | `desktop/redeem` | Pairing refused or ended by the browser |
| 403 | `native_only` | Desktop and match redemption | Origin, Cookie or Sec-Fetch-Site present |
| 403 | `wrong_host` | All | Host differs from the configured authority |
| 403 | `wrong_origin` | Browser | Missing or wrong Origin, or Authorization present |
| 404 | `not_found` | All | Unknown path or query string |
| 404 | `unknown_match` | Pass issuance | Match is unconfigured |
| 405 | `post_required` | All | Method other than POST |
| 410 | `invalid_pass` | Match redemption | Unknown, mismatched, expired, revoked or consumed pass |
| 410 | `invalid_pair` | `challenge`, `approve`, `deny`, `desktop/redeem`, `desktop/cancel` | Unknown, mismatched, unavailable, cancelled, expired or consumed code |
| 413 | `too_large` | All | Body exceeds 4096 bytes |
| 415 | `json_required` | All | Wrong content type, charset or content encoding |
| 429 | `slow_down` | Address-limited routes and `desktop/redeem` | Wait for `Retry-After` before retrying |
| 500 | `internal_error` | All | Unexpected server failure |
| 503 | `busy` | Address-limited routes, `challenge`, `desktop/start`, `desktop/redeem` | Capacity reached. A pending approval survives a failed session allocation. |
