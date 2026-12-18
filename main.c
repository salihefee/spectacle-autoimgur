#define _GNU_SOURCE
#include "uploader.h"

#include <curl/curl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void usage(FILE *out, const char *program) {
    fprintf(out, "Usage: IMGUR_CLIENT_ID=... %s [-d DIRECTORY]\n"
                 "       %s [DIRECTORY] CLIENT_ID\n"
                 "Default directory: $HOME/Pictures/Screenshots\n",
            program, program);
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

    char client_id[129];
    if (!id || !*id || strlen(id) >= sizeof client_id ||
        strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(id)) {
        fprintf(stderr, "Missing or invalid Imgur client ID.\n");
        usage(stderr, argv[0]);
        return EXIT_FAILURE;
    }
    strcpy(client_id, id);
    unsetenv("IMGUR_CLIENT_ID");

    char *default_path = NULL;
    if (!path) {
        const char *home = getenv("HOME");
        if (!home || !*home || asprintf(&default_path, "%s/Pictures/Screenshots", home) < 0) {
            fprintf(stderr, "Cannot determine default directory. Set HOME or specify a directory.\n");
            return EXIT_FAILURE;
        }
        path = default_path;
    }

    // An early exit from the clipboard helper must not kill the watcher.
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        fprintf(stderr, "Could not initialize libcurl.\n");
    } else {
        watch_directory(path, client_id);
        curl_global_cleanup();
    }
    free(default_path);
    return EXIT_FAILURE;
}
