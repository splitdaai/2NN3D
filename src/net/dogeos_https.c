/* dogeos_https.c: bounded worker-only requests to the configured authentication service. */

#include "dogeos_https.h"

#include <assert.h>
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>

enum {
    URL_BYTES = 512,
    VERIFY_HOST = 2,
    CONNECT_SECONDS = 2,
    REQUEST_SECONDS = 5,
    MAX_RETRY_SECONDS = 86400,
    MS_PER_SECOND = 1000
};

/* Append a complete libcurl chunk or abort the transfer at the response limit. */
static size_t receive_body(char *bytes, size_t size, size_t count, void *context);

/* Configure one fresh handle. No connection or credential state survives a POST. */
static bool configure(CURL *curl, const https_request_t *request, const char *url,
                      https_reply_t *reply);

/* Collect the HTTP status and a bounded delay in milliseconds after a complete transfer. */
static void read_status(CURL *curl, https_reply_t *reply);

bool https_init(void)
{
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        return false;
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    /* With NOSIGNAL a synchronous resolver could stall shutdown indefinitely. */
    if (info && (info->features & CURL_VERSION_ASYNCHDNS))
        return true;
    curl_global_cleanup();
    return false;
}

void https_deinit(void)
{
    curl_global_cleanup();
}

void https_post(const https_request_t *request, https_reply_t *reply)
{
    assert(request && reply);
    *reply = (https_reply_t){0};
    char url[URL_BYTES];
    int n = snprintf(url, sizeof(url), "%s/auth/desktop/%s", request->origin, request->route);
    if (n < 0 || (size_t)n >= sizeof(url))
        return;
    CURL *curl = curl_easy_init();
    if (!curl)
        return;
    struct curl_slist *headers = curl_slist_append(NULL, "Content-Type: application/json");
    if (headers && curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) == CURLE_OK &&
        configure(curl, request, url, reply) && curl_easy_perform(curl) == CURLE_OK)
        read_status(curl, reply);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
}

static size_t receive_body(char *bytes, size_t size, size_t count, void *context)
{
    https_reply_t *reply = context;
    assert(reply && reply->size <= HTTPS_BODY_LIMIT);
    if (!size || count > (HTTPS_BODY_LIMIT - reply->size) / size)
        return 0;
    size_t length = size * count;
    memcpy(reply->body + reply->size, bytes, length);
    reply->size += length;
    return length;
}

static bool configure(CURL *curl, const https_request_t *request, const char *url,
                      https_reply_t *reply)
{
    assert(curl && request && url && reply);
    if (request->ca_file[0] &&
        curl_easy_setopt(curl, CURLOPT_CAINFO, request->ca_file) != CURLE_OK)
        return false;
    if (request->bearer &&
        (curl_easy_setopt(curl, CURLOPT_HTTPAUTH, (long)CURLAUTH_BEARER) != CURLE_OK ||
         curl_easy_setopt(curl, CURLOPT_XOAUTH2_BEARER, request->bearer) != CURLE_OK))
        return false;
    return curl_easy_setopt(curl, CURLOPT_URL, url) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https") == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, (long)VERIFY_HOST) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, (long)CONNECT_SECONDS) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long)REQUEST_SECONDS) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "{}") == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_body) == CURLE_OK &&
           curl_easy_setopt(curl, CURLOPT_WRITEDATA, reply) == CURLE_OK;
}

static void read_status(CURL *curl, https_reply_t *reply)
{
    assert(curl && reply);
    curl_off_t seconds = 0;
    if (curl_easy_getinfo(curl, CURLINFO_RETRY_AFTER, &seconds) != CURLE_OK)
        return;
    if (seconds > MAX_RETRY_SECONDS)
        seconds = MAX_RETRY_SECONDS;
    if (seconds > 0)
        reply->retry_ms = (uint64_t)seconds * MS_PER_SECOND;
    (void)curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &reply->status);
}
