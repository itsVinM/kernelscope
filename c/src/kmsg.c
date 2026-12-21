#include "da_internal.h"

#include <errno.h>

#ifdef __linux__

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define KMSG_MAX_BYTES (4u << 20)
#define KMSG_DEFAULT_RECORDS 2000u

static int64_t boot_epoch_ns(void) {
    struct timespec realtime, boottime;
    if (clock_gettime(CLOCK_REALTIME, &realtime) != 0) {
        return 0;
    }
    if (clock_gettime(CLOCK_BOOTTIME, &boottime) != 0) {
        return 0;
    }
    return (int64_t)(realtime.tv_sec - boottime.tv_sec) * 1000000000LL +
           (realtime.tv_nsec - boottime.tv_nsec);
}

static void derive_subsystem(const char *message, char *out, size_t len) {
    size_t n = 0;
    while (message[n] && message[n] != ' ' && message[n] != ':' &&
           message[n] != '\t' && n + 1 < len) {
        out[n] = message[n];
        n++;
    }
    out[n] = '\0';
    if (!out[0]) {
        snprintf(out, len, "kernel");
    }
}

int da_collect_kmsg(da_queue *q, uint32_t max_records) {
    int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    char *buf = malloc(KMSG_MAX_BYTES);
    if (!buf) {
        close(fd);
        errno = ENOMEM;
        return -1;
    }

    size_t used = 0;
    for (;;) {
        if (used >= KMSG_MAX_BYTES) {
            break;
        }
        ssize_t n = read(fd, buf + used, KMSG_MAX_BYTES - used);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            int err = errno;
            free(buf);
            close(fd);
            errno = err;
            return -1;
        }
        if (n == 0) {
            break;
        }
        used += (size_t)n;
    }
    close(fd);

    uint32_t total = 0;
    for (size_t i = 0; i < used; i++) {
        if (buf[i] == '\n') {
            total++;
        }
    }
    if (used && buf[used - 1] != '\n') {
        total++;
    }

    uint32_t limit = max_records ? max_records : KMSG_DEFAULT_RECORDS;
    uint32_t skip = total > limit ? total - limit : 0;
    uint32_t seen = 0;
    uint32_t emitted = 0;
    int64_t epoch = boot_epoch_ns();
    char *line = buf;
    int rc = 0;

    for (size_t i = 0; i <= used; i++) {
        if (i != used && buf[i] != '\n') {
            continue;
        }
        if (i != used) {
            buf[i] = '\0';
        }
        if (seen++ < skip) {
            line = buf + i + 1;
            continue;
        }
        unsigned priority = 0, flags = 0;
        unsigned long long seq = 0, usec = 0;
        char *semi = strchr(line, ';');
        if (semi) {
            if (sscanf(line, "%u,%llu,%llu,%u", &priority, &seq, &usec,
                       &flags) == 4) {
                const char *message = semi + 1;
                char subsystem[64];
                derive_subsystem(message, subsystem, sizeof subsystem);
                int64_t ts_ns = epoch + (int64_t)usec * 1000LL;
                if (da_queue_push(q, DA_EV_KERNEL_LOG, DA_SRC_KMSG, ts_ns, 0,
                                  0, priority, seq, 0, message, subsystem,
                                  "kmsg", "kernel", NULL, NULL, NULL, NULL,
                                  NULL, 0) != 0) {
                    rc = -1;
                    break;
                }
                emitted++;
            }
        }
        line = buf + i + 1;
        if (max_records && emitted >= max_records) {
            break;
        }
    }

    free(buf);
    return rc;
}

#else /* !__linux__ */

int da_collect_kmsg(da_queue *q, uint32_t max_records) {
    (void)q;
    (void)max_records;
    errno = ENOTSUP;
    return -1;
}

#endif
