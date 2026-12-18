#include "uploader.h"

#include <cJSON.h>
#include <curl/curl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct response {
    char body[65536];
    size_t used;
};

static size_t receive_body(char *data, size_t size, size_t count, void *context) {
    struct response *response = context;
    if (size != 1 || count >= sizeof response->body - response->used)
        return 0;
    memcpy(response->body + response->used, data, count);
    response->used += count;
    response->body[response->used] = '\0';
    return count;
}

struct image_source {
    int fd;
    off_t remaining;
};

static size_t read_image(char *buffer, size_t size, size_t count, void *context) {
    struct image_source *source = context;
    if (!source->remaining)
        return 0;
    // Never send bytes appended after fstat or silently accept a truncated file.
    size_t bytes = size * count;
    if ((uintmax_t)source->remaining < bytes)
        bytes = (size_t)source->remaining;
    ssize_t n;
    do {
        n = read(source->fd, buffer, bytes);
    } while (n < 0 && errno == EINTR);
    if (n <= 0)
        return CURL_READFUNC_ABORT;
    source->remaining -= n;
    return (size_t)n;
}

static char *parse_link(const struct response *response) {
    if (!response->used || memchr(response->body, '\0', response->used))
        return NULL;
    cJSON *root = cJSON_ParseWithOpts(response->body, NULL, 1);
    if (!root)
        return NULL;
    const cJSON *success = cJSON_GetObjectItemCaseSensitive(root, "success");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "link"));
    const char prefix[] = "https://i.imgur.com/";
    char *result = NULL;
    if (cJSON_IsTrue(success) && url && !strncmp(url, prefix, sizeof prefix - 1) &&
        url[sizeof prefix - 1] && !strpbrk(url, " \t\r\n"))
        result = strdup(url);
    cJSON_Delete(root);
    return result;
}

static void log_timings(CURL *curl, off_t size) {
    double ready = 0, total = 0;
    long connections = 0;
    curl_easy_getinfo(curl, CURLINFO_PRETRANSFER_TIME, &ready);
    curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &total);
    curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &connections);
    printf("Upload: %jd bytes, total %.0f ms, setup %.0f ms, new connections %ld",
           (intmax_t)size, total * 1000, ready * 1000, connections);
#if LIBCURL_VERSION_NUM >= 0x080a00
    curl_off_t sent = 0;
    if (curl_easy_getinfo(curl, CURLINFO_POSTTRANSFER_TIME_T, &sent) == CURLE_OK &&
        sent > 0) {
        printf(", send %.0f ms, response %.0f ms", sent / 1000.0 - ready * 1000,
               total * 1000 - sent / 1000.0);
    }
#endif
    putchar('\n');
}

char *upload_image(CURL *curl, int fd, off_t size, const char *filename, const char *client_id) {
#ifdef LOCAL_TEST_SERVER
    const char *endpoint = getenv("TEST_ENDPOINT");
#else
    const char *endpoint = "https://api.imgur.com/3/image";
#endif
    char header[160];
    snprintf(header, sizeof header, "Authorization: Client-ID %s", client_id);
    struct image_source source = {fd, size};
    struct response response = {0};
    char *url = NULL;
    struct curl_slist *headers = curl_slist_append(NULL, header);
    curl_mime *mime = curl_mime_init(curl);
    curl_mimepart *image = mime ? curl_mime_addpart(mime) : NULL;
    if (!headers || !image ||
        curl_mime_name(image, "image") ||
        curl_mime_filename(image, filename) ||
        curl_mime_data_cb(image, size, read_image, NULL, NULL, &source) ||
        curl_easy_setopt(curl, CURLOPT_URL, endpoint) ||
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) ||
        curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime) ||
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_body) ||
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response) ||
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L)) {
        fprintf(stderr, "Failed to prepare Imgur upload.\n");
        goto cleanup;
    }

    CURLcode result = curl_easy_perform(curl);
    log_timings(curl, size);
    long status = 0;
    if (result != CURLE_OK) {
        fprintf(stderr, "Upload failed: %s\n", curl_easy_strerror(result));
    } else if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK ||
               status < 200 || status >= 300) {
        fprintf(stderr, "Imgur returned HTTP %ld.\n", status);
    } else {
        url = parse_link(&response);
        if (!url)
            fprintf(stderr, "Missing or invalid Imgur success response.\n");
    }

cleanup:
    // Release per-request pointers while retaining reusable connections.
    curl_easy_reset(curl);
    curl_mime_free(mime);
    curl_slist_free_all(headers);
    return url;
}
