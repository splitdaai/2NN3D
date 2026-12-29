/* tls.c: libcurl owns the verified stream. tcp.c owns the upgrade and all frames. */

#include <assert.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native.h"

enum { TLS_HOST_CHECK = 2, TLS_URL_BYTES = 512 };

struct native_tls {
    CURLM *multi;
    CURL *stream;
    bool attached;
};

/* Configure one connect-only HTTPS handle. No HTTP requests or redirects. */
static bool tls_configure(CURL *stream, const net_config_t *config);

bool native_tls_start(native_net_t *net)
{
    assert(net && !net->server && net->config.secure);
    const struct sockaddr_storage remote = {0};
    native_peer_t *peer = native_claim(net, &remote, 0);
    if (!peer || !native_request(net, peer) || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        return false;
    struct native_tls *tls = calloc(1, sizeof(*tls));
    if (!tls) {
        curl_global_cleanup();
        return false;
    }
    peer->tls = tls; /* The endpoint owns partial initialization from this point. */
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    if (!info || !(info->features & CURL_VERSION_ASYNCHDNS))
        return false;
    tls->multi = curl_multi_init();
    tls->stream = curl_easy_init();
    if (!tls->multi || !tls->stream || !tls_configure(tls->stream, &net->config))
        return false;
    if (curl_multi_add_handle(tls->multi, tls->stream) != CURLM_OK)
        return false;
    tls->attached = true;
    peer->phase = SLOT_CONNECTING;
    return true;
}

void native_tls_poll(native_net_t *net, native_peer_t *peer)
{
    assert(net && peer && peer->tls);
    CURLM *multi = peer->tls->multi;
    int running = 0;
    if (curl_multi_perform(multi, &running) != CURLM_OK) {
        native_end(net, peer);
        return;
    }
    if (running)
        return;
    int remaining = 0;
    CURLMsg *done = curl_multi_info_read(multi, &remaining);
    if (!done || done->msg != CURLMSG_DONE || done->data.result != CURLE_OK) {
        native_end(net, peer);
        return;
    }
    /* Keep the easy handle attached for the entire connect-only session. */
    peer->phase = SLOT_UPGRADE;
}

bool native_tls_send(native_peer_t *peer)
{
    assert(peer && peer->tls && peer->tx_offset <= peer->tx_size);
    if (!peer->tx_size)
        return true;
    size_t sent = 0;
    CURLcode status = curl_easy_send(peer->tls->stream, peer->tx + peer->tx_offset,
                                     peer->tx_size - peer->tx_offset, &sent);
    if (status == CURLE_AGAIN)
        return true;
    if (status != CURLE_OK)
        return false;
    peer->tx_offset += sent;
    if (peer->tx_offset == peer->tx_size) {
        peer->tx_offset = 0;
        peer->tx_size = 0;
    }
    return true;
}

bool native_tls_receive(native_peer_t *peer)
{
    assert(peer && peer->tls && peer->input_size < sizeof(peer->input));
    size_t received = 0;
    CURLcode status = curl_easy_recv(peer->tls->stream, peer->input + peer->input_size,
                                     sizeof(peer->input) - peer->input_size, &received);
    if (status == CURLE_AGAIN)
        return true;
    if (status != CURLE_OK || !received)
        return false;
    peer->input_size += received;
    return true;
}

void native_tls_destroy(struct native_tls *tls)
{
    if (!tls)
        return;
    if (tls->attached)
        (void)curl_multi_remove_handle(tls->multi, tls->stream);
    if (tls->stream)
        curl_easy_cleanup(tls->stream);
    if (tls->multi)
        (void)curl_multi_cleanup(tls->multi);
    free(tls);
    curl_global_cleanup();
}

static bool tls_configure(CURL *stream, const net_config_t *config)
{
    assert(stream && config && config->host);
    const char *host = config->host;
    if (!*host || strpbrk(host, "/\\?#@[]% \t\r\n"))
        return false;
    bool ipv6 = strchr(host, ':') != NULL;
    char url[TLS_URL_BYTES];
    int n = snprintf(url, sizeof(url), "https://%s%s%s:%u/", ipv6 ? "[" : "", host,
                     ipv6 ? "]" : "", (unsigned)config->port);
    if (n < 0 || (size_t)n >= sizeof(url))
        return false;
    if (config->ca_file && curl_easy_setopt(stream, CURLOPT_CAINFO, config->ca_file) != CURLE_OK)
        return false;
    return curl_easy_setopt(stream, CURLOPT_URL, url) == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_PROTOCOLS_STR, "https") == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1)
               == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_CONNECT_ONLY, 1L) == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2) ==
               CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_SSL_VERIFYHOST, (long)TLS_HOST_CHECK) == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_QUICK_EXIT, 1L) == CURLE_OK &&
           curl_easy_setopt(stream, CURLOPT_CONNECTTIMEOUT_MS, (long)NATIVE_HANDSHAKE_MS)
               == CURLE_OK;
}
