/* wss.c: drive an outbound client through a TLS proxy to the native echo listener. */
#include <string.h>
#include <time.h>

#include "packet_test.h"

enum {
    POLLS = 6000, QUIT_POLLS = 100, SLEEP_NS = 1000000, ECHOES = 4,
    PRESSURE_MESSAGES = 16000, PRESSURE_POLLS = 100000
};
static const uint8_t MESSAGE[NET_DATAGRAM_BYTES] = {7, 0, 255, 1};
static const struct timespec PAUSE = {.tv_nsec = SLEEP_NS};

/* Return after disconnect or after deliberately abandoning a pending connection. */
static void exchange(net_t *client, const char *scenario);
/* Force queued TLS output, retry only rejected sends and verify every accepted byte. */
static void pressure(net_t *client, net_peer_t peer);

int main(int argc, char **argv)
{
    CHECK(argc == 4);
    net_config_t cfg = {
        .carrier = NET_UDP, .host = "127.0.0.1", .port = (uint16_t)strtoul(argv[1], NULL, 10),
        .origin = "https://localhost", .secure = true, .ca_file = *argv[2] ? argv[2] : NULL
    };
    net_t *client = NULL;
    CHECK(net_connect(&client, &cfg) == NET_ERR_UNSUPPORTED && !client);
    cfg.carrier = NET_WEBSOCKET;
    uint16_t port = 0;
    CHECK(net_listen(&client, &port, &cfg) == NET_ERR_UNSUPPORTED && !client);
    CHECK(net_connect(&client, &cfg) == NET_OK && net_is_wss(client));
    exchange(client, argv[3]);
    net_destroy(client);
    return EXIT_SUCCESS;
}

static void exchange(net_t *client, const char *scenario)
{
    bool refuse = !strcmp(scenario, "refuse");
    bool opened = false;
    size_t replies = 0;
    for (size_t i = 0; i < POLLS; i++) {
        if (i == QUIT_POLLS && !strcmp(scenario, "quit"))
            return;
        net_event_t event = {0};
        net_status_t status = net_poll(client, &event);
        if (status == NET_EMPTY) {
            nanosleep(&PAUSE, NULL);
            continue;
        }
        CHECK(status == NET_OK && strcmp(scenario, "quit"));
        if (event.kind == NET_DISCONNECTED) {
            CHECK(opened != refuse && (refuse || !strcmp(scenario, "drop") || replies == ECHOES));
            CHECK(net_send(client, event.peer, MESSAGE, sizeof(MESSAGE)) == NET_ERR_PEER);
            return;
        }
        CHECK(!refuse);
        if (event.kind == NET_CONNECTED) {
            CHECK(!opened);
            if (!strcmp(scenario, "pressure")) {
                pressure(client, event.peer);
                return;
            }
            opened = true;
        } else {
            CHECK(opened && event.size == sizeof(MESSAGE));
            CHECK(!memcmp(event.bytes, MESSAGE, sizeof(MESSAGE)));
            replies++;
        }
        status = replies == ECHOES ? net_disconnect(client, event.peer) :
                 net_send(client, event.peer, MESSAGE, sizeof(MESSAGE));
        CHECK(status == NET_OK);
    }
    CHECK(false);
}

static void pressure(net_t *client, net_peer_t peer)
{
    uint32_t sent = 0;
    uint32_t received = 0;
    bool backed_up = false;
    uint8_t message[NET_DATAGRAM_BYTES] = {0};
    for (size_t i = 0; i < PRESSURE_POLLS && received < PRESSURE_MESSAGES; i++) {
        bool progress = false;
        if (sent < PRESSURE_MESSAGES) {
            memcpy(message, &sent, sizeof(sent));
            net_status_t status = net_send(client, peer, message, sizeof(message));
            CHECK(status == NET_OK || status == NET_DROPPED);
            if (status == NET_OK) {
                sent++;
                progress = true;
            } else
                backed_up = true;
        }
        net_event_t event = {0};
        net_status_t status = net_poll(client, &event);
        CHECK(status == NET_OK || status == NET_EMPTY);
        if (status == NET_OK) {
            CHECK(event.kind == NET_DATAGRAM && event.size == sizeof(message));
            memcpy(message, &received, sizeof(received));
            CHECK(!memcmp(event.bytes, message, sizeof(message)));
            received++;
        } else if (!progress) {
            nanosleep(&PAUSE, NULL);
        }
    }
    CHECK(backed_up && sent == PRESSURE_MESSAGES && received == sent);
}
