# Game network transport

Link `nn3d_net` and include `nn3d/net.h`. A game calls `net_listen` or `net_connect` once,
then calls `net_poll` regularly on its game or server thread. `NET_OK` delivers one connection,
datagram or disconnection event. `NET_EMPTY` ends the current drain. UDP skips discarded
datagrams within a bounded receive loop. If it returns `NET_AGAIN`, poll again while the
game tick has time left. Pass the event's opaque peer handle to
`net_send` for replies. Each endpoint owns its handles until disconnection. Release endpoints
with `net_destroy`. These calls are single-threaded.

One binary WebSocket message or one UDP datagram contains up to 1,200 bytes. UDP can lose and
reorder messages. A server tracks incoming UDP source addresses on one socket. It reports a
new peer on first contact and forgets it after 60 seconds without receiving a datagram.
A WebSocket preserves message order, so a lost TCP segment delays later messages. On a slow
connection, `net_send` returns `NET_DROPPED` once a partial game frame occupies the send buffer.
The browser checks its buffered amount before sending. Games can discard stale updates.

Native listeners bind the configured IPv4 or IPv6 address and return the actual port. A listener
accepts up to 16 peers, with a default of four from one IP address. A WebSocket upgrade must finish
within five seconds, fit within 4,096 bytes and contain at most 32 headers. Provide the server
with a list of exact allowed Origin values and keep the list alive for its lifetime. A native
client supplies its Origin explicitly. Chrome and other browsers supply their page's Origin.

For `wss`, set `secure = true` on a WebSocket client. Browsers provide TLS directly. For a
native client configure CMake with `-DNN3D_WSS=ON` and libcurl 7.87+ with HTTPS and asynchronous
DNS. This uses HTTP/1.1 over TLS 1.2 or later and the engine's own WebSocket upgrade. The
client checks the hostname and certificate against system trust or a configured `ca_file`.
Poll until `NET_CONNECTED` before sending. Failure reports `NET_DISCONNECTED` without a
plaintext retry. The default native build rejects secure connections.

Native listeners speak plain `ws`. Terminate TLS at a reverse proxy, forward upgrades at
`/` and the Origin to a loopback listener on the same host. Keep the plaintext listener
private. Players behind the same proxy or NAT share one source IP. Set the
listener's `max_peers_per_address` to the number of players it should admit from that IP,
up to `NET_MAX_PEERS`. Zero selects the default of four.

## Joining a server

[`nn3d/client.h`](../../include/nn3d/client.h) runs the client half of a
[`nn3d/server.h`](../../include/nn3d/server.h) session on any carrier. Link just `nn3d_core`
for the session code. Each tick, call `client_advance` with a monotonic clock, then pass every
event from `net_poll` to `client_receive`.

```c
client_status_t status = client_advance(&client, now_ms);
if (status == CLIENT_ENDED)
    return reconnect(client_phase(&client)); /* Closed, timed out, lost or failed. */
while (net_poll(net, &event) == NET_OK) {
    (void)client_receive(&client, &datagram, &event);
    if (datagram.size)
        apply_snapshot(&datagram);
}
while (client_take(&client, &message) == CLIENT_OK)
    load_level(message.bytes, message.size);
```

`client_send` carries inputs that a newer one can replace. `client_queue` carries messages of
up to 64 KiB that must arrive in order. On `SERVER_JOIN`, call
[`server_attach_delivery`](../../include/nn3d/server.h) with the new reference, a dedicated
[`delivery_t`](../../include/nn3d/delivery.h) and a configuration using `CLIENT_RELIABLE`.
Keep that storage until `SERVER_LEAVE`. Queue messages with `delivery_send` and drain
`delivery_take` each tick using the server's elapsed milliseconds. Feed every transport
event to `server_receive`. Allow room in both receive budgets for reliable pieces and
acknowledgements alongside game inputs. `server_advance` sends at most one reliable frame
per player per tick, including retries and acknowledgements. A full send queue counts
as packet loss. Check each route's `fault` on `SERVER_TICK` so the game can remove a
player whose transfer failed while other players continue.

To reconnect, open a new endpoint and call `client_init` with a fresh unpredictable nonce.
Reliable messages from the old session do not carry over. The session has no encryption or
player authentication.

## Simulating a link

Linking just `nn3d_core` provides `net_loop_create` and the same send, poll and disconnect calls.
Create two endpoints with a seed and loss, duplication and reordering rates in parts per 10,000.
Advance either endpoint's shared virtual clock in milliseconds. Delivery uses minimum delay plus
uniform jitter, with an additional delay for reordered packets. Equal deadlines retain send
order. Each receiver can buffer 64 datagrams. Tests can reproduce a sequence by repeating the
same seed, sends and clock advances.

## Running the Chrome check

Build the tests natively and under Emscripten. From the Emscripten build directory run
`python3 -m http.server 8000 --bind 127.0.0.1 --directory tests/net`. In another terminal,
run the native build's `tests/net/nn3d_socket_test --serve http://127.0.0.1:8000`. It prints
its WebSocket port and serves localhost for two minutes. Open
`http://127.0.0.1:8000/browser.html?port=PORT` in Chrome using the printed port. The page
reports success after the native server echoes binary data and completes the close handshake.

The native tests use the published [HTTP upgrade example](https://datatracker.ietf.org/doc/html/rfc6455#section-1.3)
and [SHA-1 test vectors](https://datatracker.ietf.org/doc/html/rfc3174#section-7.3).
