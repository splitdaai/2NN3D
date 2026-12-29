/* A client and server exercise the public carrier API on ephemeral localhost ports. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nn3d/net.h"

enum {
    TEST_POLLS = 10000,
    TEST_SLEEP_NS = 1000000,
    TEST_PRESSURE_SENDS = 100000,
    FIXTURE_POLLS = 120000
};
#define TEST_ORIGIN "http://localhost"

static const uint8_t TEST_PAYLOAD[NET_DATAGRAM_BYTES] = {0, 0xff, 0, 7};

/* The client expects the full echo first, then the empty echo, then a close. */
typedef struct {
    bool received;
    bool empty_received;
    bool client_closed;
    bool server_closed;
    net_peer_t server_peer;
} echo_t;

/* Advance the borrowed client by one event. Reject unexpected replies or transport errors. */
static bool echo_client(echo_t *echo, net_t *client);
/* Echo one datagram on the borrowed server. Record the connection and close events. */
static bool echo_server(echo_t *echo, net_t *server);
/* Echoes each game datagram while checking the client sees the same payload. */
static bool round_trip(net_carrier_t carrier, const char *host);
/* Responds to an independent WebSocket server until it completes a clean close. */
static bool join_server(uint16_t port);
/* Leaves a client unread and fills its bounded send path. */
static bool pressure(net_t *server, net_peer_t peer);
/* Runs a localhost echo fixture for an independent client or a browser. */
static int serve(const char *origin, size_t max_peers_per_address);
/* Retry only an unqueued echo. A slow reader can back up both sides of the proxy. */
static bool serve_echo(net_t *server, const net_event_t *event);
/* Yields for actual TCP progress between polls. */
static void pause_poll(void);

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--join") == 0) {
        unsigned long port = strtoul(argv[2], NULL, 10);
        return port <= UINT16_MAX && join_server((uint16_t)port) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "--serve") == 0) {
        size_t limit = 0;
        if (argc == 4) {
            char *end = NULL;
            limit = strtoul(argv[3], &end, 10);
            if (end == argv[3] || *end != '\0' || limit > NET_MAX_PEERS)
                return EXIT_FAILURE;
        }
        return serve(argv[2], limit);
    }
    if (argc == 2 && strcmp(argv[1], "--ipv6") == 0)
        return round_trip(NET_UDP, "::1") ? EXIT_SUCCESS : EXIT_FAILURE;
    return round_trip(NET_UDP, "127.0.0.1") && round_trip(NET_WEBSOCKET, "127.0.0.1")
               ? EXIT_SUCCESS
               : EXIT_FAILURE;
}

static bool round_trip(net_carrier_t carrier, const char *host)
{
    static const char *const origins[] = {TEST_ORIGIN};
    net_config_t config = {.carrier = carrier,
                           .host = host,
                           .origin = TEST_ORIGIN,
                           .origins = origins,
                           .origin_count = 1};
    net_t *server = NULL;
    net_t *client = NULL;
    uint16_t port = 0;
    bool ok = net_listen(&server, &port, &config) == NET_OK;
    config.port = port;
    ok = ok && net_connect(&client, &config) == NET_OK;
    ok = ok && !net_is_wss(client) && !net_is_wss(server);
    echo_t echo = {0};
    for (size_t n = 0; n < TEST_POLLS && ok && !echo.client_closed; n++) {
        ok = echo_client(&echo, client) && echo_server(&echo, server);
        pause_poll();
    }
    if (ok && carrier == NET_WEBSOCKET && !echo.server_closed) {
        net_event_t event = {0};
        net_status_t status = net_poll(server, &event);
        echo.server_closed = status == NET_OK && event.kind == NET_DISCONNECTED;
    }
    ok = ok && echo.received && echo.empty_received && echo.client_closed &&
         echo.server_peer.id != 0 && (carrier == NET_UDP || echo.server_closed);
    net_destroy(client);
    net_destroy(server);
    if (ok && carrier == NET_WEBSOCKET) {
        uint16_t reopened_port = 0;
        server = NULL;
        ok = net_listen(&server, &reopened_port, &config) == NET_OK && reopened_port == port;
        net_destroy(server);
        printf("%s WebSocket restart on the same port %s\n", host, ok ? "passed" : "failed");
    }
    printf("%s %s echo and disconnect %s\n", host, carrier == NET_UDP ? "UDP" : "WebSocket",
           ok ? "passed" : "failed");
    return ok;
}

static bool echo_client(echo_t *echo, net_t *client)
{
    assert(echo != NULL);
    assert(client != NULL);
    net_event_t event = {0};
    net_status_t status = net_poll(client, &event);
    if (status != NET_OK)
        return status == NET_EMPTY || status == NET_AGAIN;
    if (event.kind == NET_CONNECTED)
        return net_send(client, event.peer, TEST_PAYLOAD, sizeof(TEST_PAYLOAD)) == NET_OK;
    if (event.kind == NET_DISCONNECTED) {
        echo->client_closed = true;
        return true;
    }
    if (event.kind != NET_DATAGRAM)
        return false;
    if (echo->received) {
        echo->empty_received = event.size == 0;
        return echo->empty_received && net_disconnect(client, event.peer) == NET_OK;
    }
    echo->received = event.size == sizeof(TEST_PAYLOAD) &&
                     memcmp(TEST_PAYLOAD, event.bytes, event.size) == 0;
    return echo->received && net_send(client, event.peer, NULL, 0) == NET_OK;
}

static bool echo_server(echo_t *echo, net_t *server)
{
    assert(echo != NULL);
    assert(server != NULL);
    net_event_t event = {0};
    net_status_t status = net_poll(server, &event);
    if (status != NET_OK)
        return status == NET_EMPTY || status == NET_AGAIN;
    if (event.kind == NET_DATAGRAM)
        return net_send(server, event.peer, event.bytes, event.size) == NET_OK;
    if (event.kind == NET_CONNECTED)
        echo->server_peer = event.peer;
    else if (event.kind == NET_DISCONNECTED)
        echo->server_closed = true;
    else
        return false;
    return true;
}

static bool join_server(uint16_t port)
{
    net_config_t config = {
        .carrier = NET_WEBSOCKET, .host = "127.0.0.1", .origin = TEST_ORIGIN, .port = port};
    net_t *client = NULL;
    if (net_connect(&client, &config) != NET_OK)
        return false;
    bool echoed = false;
    bool closed = false;
    for (size_t i = 0; i < TEST_POLLS && !closed; i++) {
        net_event_t event;
        net_status_t status = net_poll(client, &event);
        if (status == NET_OK && event.kind == NET_DATAGRAM) {
            echoed = net_send(client, event.peer, event.bytes, event.size) == NET_OK;
            if (!echoed)
                break;
        } else if (status == NET_OK && event.kind == NET_DISCONNECTED) {
            closed = true;
        } else if (status != NET_OK && status != NET_EMPTY) {
            break;
        }
        pause_poll();
    }
    net_destroy(client);
    return closed && echoed;
}

static bool pressure(net_t *server, net_peer_t peer)
{
    uint8_t bytes[NET_DATAGRAM_BYTES] = {0};
    for (size_t i = 0; i < TEST_PRESSURE_SENDS; i++) {
        net_status_t status = net_send(server, peer, bytes, sizeof(bytes));
        if (status == NET_DROPPED)
            return true;
        if (status != NET_OK)
            return false;
    }
    return false;
}

static int serve(const char *origin, size_t max_peers_per_address)
{
    net_config_t config = {
        .host = "127.0.0.1", .carrier = NET_WEBSOCKET, .origins = &origin, .origin_count = 1,
        .max_peers_per_address = max_peers_per_address};
    net_t *server = NULL;
    uint16_t port = 0;
    if (net_listen(&server, &port, &config) != NET_OK)
        return EXIT_FAILURE;
    printf("%u\n", (unsigned)port);
    fflush(stdout);
    bool ok = true;
    for (size_t n = 0; n < FIXTURE_POLLS && ok; n++) {
        net_event_t event;
        net_status_t status = net_poll(server, &event);
        if (status == NET_OK && event.kind == NET_DATAGRAM) {
            if (event.size == 1 && event.bytes[0] == 0xfe) {
                ok = pressure(server, event.peer);
                puts(ok ? "backpressure observed" : "backpressure missing");
                fflush(stdout);
            } else
                ok = serve_echo(server, &event);
        } else if (status != NET_OK && status != NET_EMPTY)
            ok = false;
        if (status == NET_EMPTY)
            pause_poll();
    }
    net_destroy(server);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

static bool serve_echo(net_t *server, const net_event_t *event)
{
    assert(server && event && event->kind == NET_DATAGRAM);
    for (size_t i = 0; i < TEST_POLLS; i++) {
        net_status_t status = net_send(server, event->peer, event->bytes, event->size);
        if (status != NET_DROPPED)
            return status == NET_OK;
        pause_poll();
    }
    return false;
}

static void pause_poll(void)
{
    struct timespec delay = {.tv_nsec = TEST_SLEEP_NS};
    (void)nanosleep(&delay, NULL);
}
