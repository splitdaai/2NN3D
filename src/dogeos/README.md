# DogeOS sign-in events

Link `nn3d_dogeos` and include [`nn3d/dogeos.h`](../../include/nn3d/dogeos.h).
The library tracks one attempt per `dogeos_t` on the game thread. The game supplies a host
that runs the wallet UI and communicates with its service. The C library makes no network
calls, signs no messages and stores no credentials.

1. Call `dogeos_init` on caller-owned storage. On a player's request, call `dogeos_begin`
   and pass the returned ID to the host. This ID correlates callbacks within the process.
   It has no authority on the server.
2. On the game thread, pass each host update to `dogeos_report` with its original request
   ID. Zero unused fields and text bytes. Marshal worker results onto this thread before
   reporting them. Keep the full 64-bit ID across a JavaScript boundary.
3. Call `dogeos_poll` in the frame callback until `DOGEOS_EMPTY`. The queue holds at most
   `DOGEOS_QUEUE_CAPACITY` events. Each successful poll returns an owned copy. Use
   `dogeos_current` to read the latest phase, request ID and public data independently
   of the queue. Closing a request returns the session to idle immediately. After
   `dogeos_deinit` the query returns an inactive snapshot.
4. Cancel a pending attempt with `dogeos_cancel` or end a signed-in session with
   `dogeos_logout`. The host must also cancel the operation or revoke the session on the
   service. Stop delivering updates before `dogeos_deinit`.

## Cosmetic display

After a live sign-in, the host can call `dogeos_set_item` with that request ID and
one [service-verified item](../../services/dogeos/README.md#optional-purchases).
Use an empty string to clear it. The host copies at most `DOGEOS_ITEM_MAX` ASCII letters,
digits, hyphens or underscores. An update leaves the sign-in event queue unchanged.
Call `dogeos_has_item` on the game thread to draw the cosmetic. Logout and expiry clear
it. An offline fixture cannot receive one. The service owns purchase authorization.

## Host updates

| Event | Public data | Meaning |
| --- | --- | --- |
| `DOGEOS_PAIRING` | Display code, up to 16 characters | Ask the player to match this code on the approval page. |
| `DOGEOS_CONNECTED` | EVM address and nonzero chain ID | A wallet is connected. The player still needs to sign in. |
| `DOGEOS_SIGNED_IN` | Player ID, up to 64 characters | Report only after the game service verifies the [wallet challenge](https://docs.dogeos.com/en/sdk/guides/sign-in). |
| `DOGEOS_REJECTED`, `DOGEOS_CANCELLED`, `DOGEOS_FAILED` | None | The pending attempt ended. |
| `DOGEOS_EXPIRED` | None | The attempt or session expired. |
| `DOGEOS_SIGNED_OUT` | None | The session ended. |

Pairing and connection are optional. Report progress once in table order. For example, a
desktop host may go directly from pairing to signed in. Closing a request discards unread
progress, including a queued sign-in. Drain the closing event before starting another
attempt. A different nonzero request ID returns `DOGEOS_STALE` before payload validation
and leaves the new attempt unchanged.

Only send public display data. Keep private redemption codes, proofs and session credentials
in the host. Treat all local events as UI state. The service must authorize protected game
actions independently.

## Browser host

For Emscripten, link `nn3d_dogeos_web` and include
[`nn3d/dogeos_web.h`](../../include/nn3d/dogeos_web.h). The
[shared page](../../services/dogeos/web/README.md) installs the host before loading
the game script. Call `dogeos_web_init` on stable caller storage during startup.
A missing host returns `DOGEOS_UNAVAILABLE` so the game can continue without a wallet.
On success, poll the session each frame, including while paused. Call
`dogeos_web_deinit` before freeing or moving it.

The page starts requests from user gestures. It keeps each 64-bit request ID inside
a closure, copies public fields synchronously through the Wasm stack and rejects stale
callbacks after detach. Only one session can be bound per module. Use the panel to
cancel or sign out so the service also receives the revocation request.

## Desktop host

Set `NN3D_DOGEOS_DESKTOP=ON` for a native SDL3 build. Link `nn3d_dogeos_desktop`
and include [`nn3d/dogeos_desktop.h`](../../include/nn3d/dogeos_desktop.h). This
target needs libcurl 7.87+ with HTTPS and asynchronous DNS, and json-c 0.15+.
The default native and browser builds have no dependency on either library.

- On Ubuntu with SDL3 installed, run `sudo apt install libcurl4-openssl-dev libjson-c-dev`.
- On macOS use the system libcurl with `brew install sdl3 json-c`.
- On Windows, run the following in PowerShell with
  [vcpkg](https://learn.microsoft.com/en-us/vcpkg/users/buildsystems/cmake-integration)
  installed. Set `VCPKG_ROOT` to its directory. The
  [curl port](https://vcpkg.io/en/package/curl.html) installs the libcurl headers,
  import library and DLL. Use the same triplet for all three dependencies.

```powershell
& "$env:VCPKG_ROOT\vcpkg.exe" install curl:x64-windows json-c:x64-windows sdl3:x64-windows
cmake -S . -B build-desktop -A x64 -DNN3D_DOGEOS_DESKTOP=ON `
  "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build-desktop --config Release --target nn3d_dogeos_desktop
```

Pass a trusted HTTPS origin, pairing path and chain from the same configuration as the
[game service](../../services/dogeos/README.md#desktop) and
[browser host](../../services/dogeos/web/README.md). Use a DNS name or IPv4 address
and an optional port. Keep credentials, paths and query strings out of the origin.
The adapter checks both the [certificate](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYPEER.html)
and [hostname](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYHOST.html). For a private
CA, `ca_file` can name a PEM bundle. The browser also needs to trust the site.

1. Call `dogeos_desktop_create(&client, &session, &config)` once on the game thread.
   This initializes the session. Keep its address stable until destroy.
2. On user input call `dogeos_begin`, `dogeos_cancel` or `dogeos_logout`. Each frame,
   including while paused, call `dogeos_desktop_update(client)` and drain `dogeos_poll`.
3. Display the public code from `DOGEOS_PAIRING`. The platform opens the fixed page via
   [SDL_OpenURL](https://wiki.libsdl.org/SDL3/SDL_OpenURL). Use `dogeos_desktop_page`
   for manual navigation if launch fails or you set `manual`. The player enters the
   code and confirms the matching game, code and wallet in the browser.
4. Display sign-in only on `DOGEOS_SIGNED_IN`. The worker keeps the session credential
   in memory and checks the session every 30 seconds. Transient failures never extend
   its original lifetime. Cancellation and logout clear local state immediately.
5. At shutdown call `dogeos_desktop_destroy(client)` before releasing game storage.
   This joins the worker. An outstanding request and best-effort revocation share a
   250 ms grace period. The worker checks for shutdown at least every 50 ms while
   waiting for network activity. A [resolver thread](https://curl.se/libcurl/c/CURLOPT_QUICK_EXIT.html)
   can finish after the client is destroyed. If revocation cannot finish, the server
   session may remain valid until it expires.

During pairing the worker honors the poll interval and `Retry-After`. Rate limiting
increases the minimum interval by five seconds. Lost replies double the retry delay
up to ten seconds, always respecting longer service delays. The next reply clears
that backoff. Retries stop at the original deadline. If a successful redemption was
lost, the next poll reports that the code was consumed. Start a new pairing in that case.

With tests enabled, Node.js and the OpenSSL CLI installed, build the
`nn3d_dogeos_desktop_test` target and run `ctest --test-dir build-desktop -C Release
-R dogeos_desktop --output-on-failure`. The test uses temporary loopback certificates.

## Match admission

Link `nn3d_dogeos_match` and include [dogeos_match.h](../../include/nn3d/dogeos_match.h).
On desktop enable both `NN3D_DOGEOS_DESKTOP` and `NN3D_WSS`. Emscripten uses the
browser host. Configure a [match and private listener](../../services/dogeos/README.md#match-passes)
on the sign-in site. The client needs only its public match name and trusted site settings.

1. After initializing the sign-in host, call `dogeos_match_create` once per host.
   Set `connection.carrier = NET_WEBSOCKET` and `connection.secure = true`. On desktop
   set the desktop host, WSS hostname, port, and HTTPS Origin. On web leave those
   fields zero to connect to the current HTTPS site.
2. Call `dogeos_match_update` after pumping sign-in every frame. The client requests a
   pass only after a verified sign-in and a successful WSS and engine handshake. It
   sends the pass as its first data message and waits for the server to confirm the
   same player ID. Only `DOGEOS_MATCH_JOINED` indicates membership. Logout drops
   the connection. After refusal or disconnection, sign out and back in to retry.
3. Call `dogeos_match_destroy` before shutting down the host.

For a custom POSIX server, link `nn3d_dogeos_gate` and use
[dogeos_gate.h](../../include/nn3d/dogeos_gate.h). Use a dedicated private WebSocket
listener, the protocol and version in `dogeos_match.h` and a fresh handshake cookie
key. Pass every server event to `dogeos_gate_event` first. The gate advances HTTPS
redemption on ticks without waiting for network activity. A transport join alone
gives no access. Require a non-null `dogeos_gate_player(gate, ref)` for every game
action and every recipient. Avoid broadcasting to pending peers. Leave cancels
pending work and removes the binding for that exact slot and generation. Destroy the
gate before the listener. See [match_server.c](match_server.c) for a complete host.

## Offline fixture

Use a `dogeos_fixture_t` to exercise the same game UI without a wallet or service.
Call `dogeos_fixture_init` with a `dogeos_fixture_config_t` containing a display code,
address, chain ID and player ID. The fixture copies the values. Pass `&fixture.session`
to `dogeos_poll` and `dogeos_current` as above.

Call `dogeos_fixture_step` with one action at a time.

| Action | Result |
| --- | --- |
| `DOGEOS_FIXTURE_ADVANCE` | Show the code, connect, simulate sign-in and log out on successive calls. |
| `DOGEOS_FIXTURE_DECLINE` | Decline sign-in while connected. |
| `DOGEOS_FIXTURE_CANCEL` | Cancel before sign-in. |
| `DOGEOS_FIXTURE_EXPIRE` | Expire the attempt or signed-in session. |

An unavailable action returns `DOGEOS_UNAVAILABLE` and leaves the session unchanged.
Drain a closing event before advancing again. Call `dogeos_fixture_deinit` when done.

Every event and live snapshot from the fixture has `fixture` set, including the idle
snapshot after logout. A regular host leaves this field clear. The flag identifies
simulation for display and testing. Only the service can authorize a player.
