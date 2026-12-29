/* browser.c: adapts browser WebSocket callbacks to the game's polled datagram interface. */

#include <emscripten/websocket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "generation.h"
#include "net_internal.h"

enum { BROWSER_QUEUE = 16, BROWSER_URL_BYTES = 1024, BROWSER_CLOSE_NORMAL = 1000 };
typedef struct {
    net_t base;
    EMSCRIPTEN_WEBSOCKET_T socket;
    net_peer_t peer;
    bool opened, announced, closing, ended, reported;
    net_event_t inbox[BROWSER_QUEUE];
    size_t read, count;
} browser_t;

/* Mark the borrowed endpoint open for the next poll. The event payload is unused. */
static bool browser_open(int type, const EmscriptenWebSocketOpenEvent *event, void *ctx);
/* Copy the borrowed binary payload into the endpoint queue if space remains.
 * Text or oversized messages start a normal close. */
static bool browser_message(int type, const EmscriptenWebSocketMessageEvent *event, void *ctx);
/* Mark the borrowed endpoint closed for the next poll regardless of the reason. */
static bool browser_close(int type, const EmscriptenWebSocketCloseEvent *event, void *ctx);
/* Serves queued lifecycle and data events in arrival order. */
static net_status_t browser_poll(net_t *net, net_event_t *out);
/* Bounds the browser's own outgoing buffer before each send. */
static net_status_t browser_send(net_t *net, net_peer_t peer, const uint8_t *bytes, size_t size);
/* Asks the browser to close with a normal status. */
static net_status_t browser_disconnect(net_t *net, net_peer_t peer);
/* Detaches callbacks before freeing the endpoint. */
static void browser_destroy(net_t *net);

static const net_ops_t BROWSER_OPS = {browser_poll, browser_send, browser_disconnect,
                                      browser_destroy};

net_status_t net_listen(net_t **out, uint16_t *out_port, const net_config_t *config)
{
    if (out == NULL || out_port == NULL || config == NULL)
        return NET_ERR_ARG;
    *out = NULL;
    return NET_ERR_UNSUPPORTED;
}

net_status_t net_connect(net_t **out, const net_config_t *config)
{
    if (out == NULL || config == NULL || config->port == 0 || config->host == NULL)
        return NET_ERR_ARG;
    *out = NULL;
    if (config->carrier != NET_WEBSOCKET || !emscripten_websocket_is_supported())
        return NET_ERR_UNSUPPORTED;
    bool ipv6 = strchr(config->host, ':') != NULL;
    char url[BROWSER_URL_BYTES];
    if (*config->host == '\0' || strpbrk(config->host, "/\\?#@[]% \t\r\n") != NULL)
        return NET_ERR_ARG;
    int n = snprintf(url, sizeof(url), "%s://%s%s%s:%u/", config->secure ? "wss" : "ws",
                     ipv6 ? "[" : "", config->host, ipv6 ? "]" : "", (unsigned)config->port);
    if (n < 0 || (size_t)n >= sizeof(url))
        return NET_ERR_ARG;
    browser_t *b = calloc(1, sizeof(*b));
    if (b == NULL)
        return NET_ERR_ALLOC;
    b->base.ops = &BROWSER_OPS;
    b->base.wss = config->secure;
    b->peer.id = nn_issue_generation();
    if (b->peer.id == 0) {
        free(b);
        return NET_ERR_ALLOC;
    }
    EmscriptenWebSocketCreateAttributes attr = {.url = url, .createOnMainThread = true};
    b->socket = emscripten_websocket_new(&attr);
    if (b->socket <= 0 ||
        emscripten_websocket_set_onopen_callback(b->socket, b, browser_open) !=
            EMSCRIPTEN_RESULT_SUCCESS ||
        emscripten_websocket_set_onmessage_callback(b->socket, b, browser_message) !=
            EMSCRIPTEN_RESULT_SUCCESS ||
        emscripten_websocket_set_onclose_callback(b->socket, b, browser_close) !=
            EMSCRIPTEN_RESULT_SUCCESS) {
        browser_destroy(&b->base);
        return NET_ERR_IO;
    }
    *out = &b->base;
    return NET_OK;
}

static bool browser_open(int type, const EmscriptenWebSocketOpenEvent *event, void *ctx)
{
    (void)type;
    (void)event;
    ((browser_t *)ctx)->opened = true;
    return true;
}

static bool browser_message(int type, const EmscriptenWebSocketMessageEvent *event, void *ctx)
{
    (void)type;
    browser_t *b = ctx;
    if (event->isText || event->numBytes > NET_DATAGRAM_BYTES) {
        (void)browser_disconnect(&b->base, b->peer);
        return true;
    }
    if (b->closing || b->count == BROWSER_QUEUE)
        return true;
    size_t i = (b->read + b->count) % BROWSER_QUEUE;
    b->inbox[i] = (net_event_t){.kind = NET_DATAGRAM, .peer = b->peer, .size = event->numBytes};
    if (event->numBytes != 0)
        memcpy(b->inbox[i].bytes, event->data, event->numBytes);
    b->count++;
    return true;
}

static bool browser_close(int type, const EmscriptenWebSocketCloseEvent *event, void *ctx)
{
    (void)type;
    (void)event;
    ((browser_t *)ctx)->ended = true;
    return true;
}

static net_status_t browser_poll(net_t *net, net_event_t *out)
{
    browser_t *b = (browser_t *)net;
    if (b->opened && !b->announced) {
        b->announced = true;
        *out = (net_event_t){.kind = NET_CONNECTED, .peer = b->peer};
        return NET_OK;
    }
    if (b->count != 0) {
        *out = b->inbox[b->read];
        b->read = (b->read + 1) % BROWSER_QUEUE;
        b->count--;
        return NET_OK;
    }
    if (b->ended && !b->reported) {
        b->reported = true;
        *out = (net_event_t){.kind = NET_DISCONNECTED, .peer = b->peer};
        return NET_OK;
    }
    return NET_EMPTY;
}

static net_status_t browser_send(net_t *net, net_peer_t peer, const uint8_t *bytes, size_t size)
{
    browser_t *b = (browser_t *)net;
    if (peer.id != b->peer.id || !b->opened || b->closing || b->ended)
        return NET_ERR_PEER;
    size_t pending = 0;
    if (emscripten_websocket_get_buffered_amount(b->socket, &pending) != EMSCRIPTEN_RESULT_SUCCESS)
        return NET_ERR_IO;
    if (pending >= NET_DATAGRAM_BYTES)
        return NET_DROPPED;
    return emscripten_websocket_send_binary(b->socket, (void *)bytes, (uint32_t)size) ==
                   EMSCRIPTEN_RESULT_SUCCESS
               ? NET_OK
               : NET_ERR_IO;
}

static net_status_t browser_disconnect(net_t *net, net_peer_t peer)
{
    browser_t *b = (browser_t *)net;
    if (peer.id != b->peer.id || b->closing || b->ended)
        return NET_ERR_PEER;
    if (emscripten_websocket_close(b->socket, BROWSER_CLOSE_NORMAL, "") !=
        EMSCRIPTEN_RESULT_SUCCESS)
        return NET_ERR_IO;
    b->closing = true;
    return NET_OK;
}

static void browser_destroy(net_t *net)
{
    browser_t *b = (browser_t *)net;
    if (b->socket > 0) {
        if (!b->closing && !b->ended)
            (void)emscripten_websocket_close(b->socket, BROWSER_CLOSE_NORMAL, "");
        (void)emscripten_websocket_delete(b->socket);
    }
    free(b);
}
