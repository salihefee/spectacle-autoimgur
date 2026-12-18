#ifndef UPLOADER_H
#define UPLOADER_H

#include <sys/types.h>
#include <curl/curl.h>

void notify_success(int fd);

// Runs until the watch fails. Individual upload failures are recoverable.
void watch_directory(const char *path, const char *client_id);

// Borrows an open file at offset zero. The caller owns the returned URL.
char *upload_image(CURL *curl, int fd, off_t size, const char *filename, const char *client_id);

#endif
