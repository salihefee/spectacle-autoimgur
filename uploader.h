#ifndef UPLOADER_H
#define UPLOADER_H

#include <sys/types.h>
#include <curl/curl.h>

// Exactly one destination is configured: Imgur, or a server that accepts
// authenticated HTTP PUT requests, such as nginx with WebDAV.
struct backend {
    const char *imgur_client_id;
    const char *upload_url;  // PUT prefix ending in '/'
    const char *public_url;  // Link prefix ending in '/'
    const char *credentials; // user:password for HTTP basic auth
    int notify;              // Desktop notification after each copied link
};

void notify_success(int fd, const char *title);

// Runs until the watch fails. Individual upload failures are recoverable.
void watch_directory(const char *path, const struct backend *backend);

// Borrows an open file at offset zero. The caller owns the returned URL.
char *upload_image(CURL *curl, int fd, off_t size, int png, const struct backend *backend);

#endif
