#define _GNU_SOURCE
#include "uploader.h"

#include <curl/curl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static void usage(FILE *out, const char *program) {
    fprintf(out, "Usage: IMGUR_CLIENT_ID=... %s [-d DIRECTORY]\n"
                 "       UPLOAD_URL=... PUBLIC_URL=... UPLOAD_CREDENTIALS=... %s [-d DIRECTORY]\n"
                 "       %s [DIRECTORY] CLIENT_ID\n"
                 "Default directory: $HOME/Pictures/Screenshots\n"
                 "Set NOTIFY=0 to turn off desktop notifications.\n",
            program, program, program);
}

// Copies a non-empty variable and removes it so child processes never see it.
static char *take_env(const char *name) {
    const char *value = getenv(name);
    char *copy = value && *value ? strdup(value) : NULL;
    unsetenv(name);
    return copy;
}

// Unset or empty means on. Returns -1 for an unrecognized value.
static int parse_switch(const char *value) {
    static const char *const on[] = {"1", "true", "yes", "on"};
    static const char *const off[] = {"0", "false", "no", "off"};
    if (!value || !*value)
        return 1;
    for (size_t i = 0; i < sizeof on / sizeof *on; i++) {
        if (!strcasecmp(value, on[i]))
            return 1;
        if (!strcasecmp(value, off[i]))
            return 0;
    }
    return -1;
}

static int valid_prefix(const char *url) {
#ifdef LOCAL_TEST_SERVER
    if (!strncmp(url, "http://", 7))
        url += 7;
    else
#endif
    if (!strncmp(url, "https://", 8))
        url += 8;
    else
        return 0;
    size_t length = strlen(url);
    if (length < 2 || length > 512 || url[length - 1] != '/' || url[0] == '/')
        return 0;
    for (; *url; url++)
        if ((unsigned char)*url <= ' ' || *url == 0x7f)
            return 0;
    return 1;
}

static int valid_credentials(const char *credentials) {
    if (!strchr(credentials, ':') || strlen(credentials) > 512)
        return 0;
    for (; *credentials; credentials++)
        if ((unsigned char)*credentials < ' ' || *credentials == 0x7f)
            return 0;
    return 1;
}

int main(int argc, char **argv) {
    const char *path = NULL;
    const char *id = NULL;
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        usage(stdout, argv[0]);
        return EXIT_SUCCESS;
    }
    if (argc == 1 || (argc == 3 && !strcmp(argv[1], "-d"))) {
        id = getenv("IMGUR_CLIENT_ID");
        if (argc == 3)
            path = argv[2];
    } else if ((argc == 2 || argc == 3) && argv[1][0] != '-') {
        struct stat info;
        if (argc == 3)
            path = argv[1];
        else if (stat(argv[1], &info) == 0 && S_ISDIR(info.st_mode)) {
            usage(stderr, argv[0]);
            return EXIT_FAILURE;
        }
        id = argv[argc - 1];
    }

    char *upload_url = take_env("UPLOAD_URL");
    char *public_url = take_env("PUBLIC_URL");
    char *credentials = take_env("UPLOAD_CREDENTIALS");
    struct backend backend = {NULL, upload_url, public_url, credentials,
                              parse_switch(getenv("NOTIFY"))};
    char *default_path = NULL;
    char client_id[129];
    if (id && !*id)
        id = NULL;
    if (backend.notify < 0) {
        fprintf(stderr, "NOTIFY must be 1 or 0.\n");
        goto done;
    }
    if (upload_url || public_url || credentials) {
        if (id) {
            fprintf(stderr, "Configure either Imgur or UPLOAD_URL, not both.\n");
            goto done;
        }
        if (!upload_url || !valid_prefix(upload_url) || !public_url || !valid_prefix(public_url)) {
            fprintf(stderr, "UPLOAD_URL and PUBLIC_URL must be https:// URLs ending in /.\n");
            goto done;
        }
        if (!credentials || !valid_credentials(credentials)) {
            fprintf(stderr, "UPLOAD_CREDENTIALS must be user:password.\n");
            goto done;
        }
    } else if (!id || strlen(id) >= sizeof client_id ||
        strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(id)) {
        fprintf(stderr, "Missing or invalid Imgur client ID.\n");
        usage(stderr, argv[0]);
        goto done;
    } else {
        strcpy(client_id, id);
        backend.imgur_client_id = client_id;
    }
    unsetenv("IMGUR_CLIENT_ID");

    if (!path) {
        const char *home = getenv("HOME");
        if (!home || !*home || asprintf(&default_path, "%s/Pictures/Screenshots", home) < 0) {
            fprintf(stderr, "Cannot determine default directory. Set HOME or specify a directory.\n");
            goto done;
        }
        path = default_path;
    }

    // An early exit from the clipboard helper must not kill the watcher.
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        fprintf(stderr, "Could not initialize libcurl.\n");
    } else {
        watch_directory(path, &backend);
        curl_global_cleanup();
    }
done:
    free(default_path);
    free(upload_url);
    free(public_url);
    free(credentials);
    // The watcher only returns on failure.
    return EXIT_FAILURE;
}
