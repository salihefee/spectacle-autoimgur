#include "uploader.h"

#include <errno.h>
#include <glib.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int copy_link(const char *url) {
    // Links are plain text. Skip wl-copy's external MIME detection.
    FILE *pipe = popen("timeout -k 1s 5s wl-copy --type text/plain", "we");
    if (!pipe) {
        perror("Starting clipboard helper");
        return 0;
    }
    int written = fputs(url, pipe) >= 0 && fflush(pipe) == 0;
    int status = pclose(pipe);
    return written && status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int complete_png(int fd, off_t size) {
    // Reject partial writes cheaply before walking the chunk boundaries.
    static const unsigned char end[] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82};
    unsigned char buf[12];
    if (size < 57 || pread(fd, buf, 12, size - 12) != 12 || memcmp(buf, end, 12))
        return 0;

    // Skip the signature and require a 13-byte IHDR, image data and final IEND.
    off_t pos = 8;
    int has_data = 0;
    while (pos < size - 12) {
        if (size - pos < 24 || pread(fd, buf, 8, pos) != 8)
            return 0;
        guint32 length;
        memcpy(&length, buf, sizeof length);
        length = GUINT32_FROM_BE(length);
        if (length > G_MAXINT32 || length > size - pos - 24)
            return 0;
        if (pos == 8 && (length != 13 || memcmp(buf + 4, "IHDR", 4)))
            return 0;
        if (!memcmp(buf + 4, "IEND", 4))
            return 0;
        if (!memcmp(buf + 4, "IDAT", 4) && length)
            has_data = 1;
        pos += 12 + (off_t)length;
    }
    return has_data && pos == size - 12;
}

struct file_version {
    dev_t device;
    off_t size;
    struct timespec modified;
};

static int first_attempt(GHashTable *attempts, const struct stat *info) {
    gint64 inode = info->st_ino;
    struct file_version *version = g_hash_table_lookup(attempts, &inode);
    if (!version) {
        gint64 *key = g_new(gint64, 1);
        *key = inode;
        version = g_new(struct file_version, 1);
        g_hash_table_insert(attempts, key, version);
    } else if (version->device == info->st_dev && version->size == info->st_size &&
               version->modified.tv_sec == info->st_mtim.tv_sec &&
               version->modified.tv_nsec == info->st_mtim.tv_nsec) {
        return 0;
    }
    // Record before sending. Even a timeout can mean the server received the image.
    *version = (struct file_version){info->st_dev, info->st_size, info->st_mtim};
    return 1;
}

static void process_file(CURL *curl, GHashTable *attempts, int directory,
                         const struct inotify_event *event, const struct backend *backend) {
    const char *name = event->name;
    const char *ext = strrchr(name, '.');
    if (name[0] == '.' || !ext)
        return;
    int png = !strcasecmp(ext, ".png");
    if (!png && ((event->mask & IN_MODIFY) ||
                 (strcasecmp(ext, ".jpg") && strcasecmp(ext, ".jpeg"))))
        return;

    // Pin the file through upload. A replacement at the same path must not
    // redirect curl to a different file. O_NONBLOCK also avoids hanging on FIFOs.
    int fd = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) {
        if (errno != ENOENT && errno != ELOOP)
            perror("Opening screenshot");
        return;
    }
    struct stat info;
    unsigned char header[8];
    const char *signature = png ? "\x89PNG\r\n\x1a\n" : "\xff\xd8\xff";
    size_t length = png ? 8 : 3;
    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode) ||
        pread(fd, header, length, 0) != (ssize_t)length || memcmp(header, signature, length)) {
        if (!(event->mask & IN_MODIFY))
            fprintf(stderr, "Skipping unreadable file or mismatched image signature.\n");
        close(fd);
        return;
    }

    if (png && !complete_png(fd, info.st_size)) {
        if (!(event->mask & IN_MODIFY))
            fprintf(stderr, "Skipping incomplete PNG.\n");
        close(fd);
        return;
    }
    if (!first_attempt(attempts, &info)) {
        close(fd);
        return;
    }

    char *url = upload_image(curl, fd, info.st_size, png, backend);
    if (url) {
        gint64 start = g_get_monotonic_time();
        int copied = copy_link(url);
        printf("Clipboard: %.0f ms\n", (g_get_monotonic_time() - start) / 1000.0);
        if (copied) {
            puts("Uploaded screenshot and copied link.");
            if (backend->notify)
                notify_success(fd, backend->imgur_client_id ? "Screenshot uploaded to Imgur"
                                                          : "Screenshot uploaded");
        } else {
            fprintf(stderr, "Upload succeeded but copying the link failed. Check wl-copy and Wayland.\n");
        }
        free(url);
    }
    close(fd);
}

static void read_events(CURL *curl, int fd, const char *path, const struct stat *original,
                        const struct backend *backend, GHashTable *attempts) {
    _Alignas(struct inotify_event) char buffer[16384];
    for (;;) {
        ssize_t count = read(fd, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            perror("Reading inotify events");
            return;
        }
        for (ssize_t pos = 0; pos < count;) {
            const struct inotify_event *event = (const void *)(buffer + pos);
            pos += sizeof *event + event->len;
            if (event->mask & IN_Q_OVERFLOW) {
                fprintf(stderr, "Watch queue overflow. Some screenshots may have been missed.\n");
                continue;
            }
            if (event->mask & (IN_IGNORED | IN_MOVE_SELF | IN_DELETE_SELF | IN_UNMOUNT)) {
                fprintf(stderr, "Watched directory moved or became unavailable.\n");
                return;
            }
            if (!event->len || (event->mask & IN_ISDIR))
                continue;

            // Holding the directory open while idle delays IN_DELETE_SELF.
            int dir = open(path, O_DIRECTORY | O_CLOEXEC | O_RDONLY);
            struct stat current;
            if (dir < 0 || fstat(dir, &current) < 0 || current.st_dev != original->st_dev ||
                current.st_ino != original->st_ino) {
                if (dir >= 0)
                    close(dir);
                fprintf(stderr, "Watched directory changed or became inaccessible.\n");
                return;
            }
            process_file(curl, attempts, dir, event, backend);
            close(dir);
        }
    }
}

void watch_directory(const char *path, const struct backend *backend) {
    int fd = inotify_init1(IN_CLOEXEC);
    if (fd < 0) {
        perror("Initializing inotify");
        return;
    }
    struct stat original;
    if (stat(path, &original) < 0 ||
        inotify_add_watch(fd, path, IN_ONLYDIR | IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_TO |
                          IN_MOVE_SELF | IN_DELETE_SELF) < 0) {
        perror("Cannot watch screenshot directory");
    } else {
        CURL *curl = curl_easy_init();
        if (!curl) {
            fprintf(stderr, "Cannot initialize upload session.\n");
            close(fd);
            return;
        }
        printf("Watching %s\n", path);
        GHashTable *attempts = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
        read_events(curl, fd, path, &original, backend, attempts);
        g_hash_table_unref(attempts);
        curl_easy_cleanup(curl);
    }
    close(fd);
}
