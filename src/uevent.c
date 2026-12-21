#include "da_internal.h"

#include <errno.h>

#ifdef __linux__

#include <linux/netlink.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void copy_value(char *out, size_t len, const char *value,
                       size_t value_len) {
    size_t n = value_len < len - 1 ? value_len : len - 1;
    memcpy(out, value, n);
    out[n] = '\0';
}

static const char *key_value(const char *tok, size_t len, const char *key) {
    size_t klen = strlen(key);
    if (len > klen && strncmp(tok, key, klen) == 0) {
        return tok + klen;
    }
    return NULL;
}

static void take_token(const char *tok, size_t len, char *action,
                       char *devpath, char *subsystem, char *driver,
                       char *modalias, char *product) {
    const char *v;
    if ((v = key_value(tok, len, "ACTION="))) {
        copy_value(action, 256, v, len - 7);
    } else if ((v = key_value(tok, len, "DEVPATH="))) {
        copy_value(devpath, 256, v, len - 8);
    } else if ((v = key_value(tok, len, "SUBSYSTEM="))) {
        copy_value(subsystem, 256, v, len - 10);
    } else if ((v = key_value(tok, len, "DRIVER="))) {
        copy_value(driver, 256, v, len - 7);
    } else if ((v = key_value(tok, len, "MODALIAS="))) {
        copy_value(modalias, 256, v, len - 9);
    } else if ((v = key_value(tok, len, "PRODUCT="))) {
        copy_value(product, 256, v, len - 8);
    }
}

int da_collect_uevent(da_queue *q, uint32_t max_records) {
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK,
                    NETLINK_KOBJECT_UEVENT);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_nl sa;
    memset(&sa, 0, sizeof sa);
    sa.nl_family = AF_NETLINK;
    sa.nl_groups = 1; /* kernel uevent multicast group */
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }

    char buf[32768];
    uint32_t count = 0;
    int rc = 0;

    for (;;) {
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            rc = -1;
            break;
        }
        if (n == 0) {
            break;
        }

        char action[256] = "", devpath[256] = "", subsystem[256] = "";
        char driver[256] = "", modalias[256] = "", product[256] = "";
        const char *p = buf;
        const char *end = buf + n;

        while (p < end) {
            size_t len = strnlen(p, (size_t)(end - p));
            if (len == 0) {
                p++;
                continue;
            }
            take_token(p, len, action, devpath, subsystem, driver, modalias,
                       product);
            if (p == buf && !action[0]) {
                /* First token is usually "action@devpath". */
                const char *at = memchr(p, '@', len);
                if (at) {
                    copy_value(action, sizeof action, p, (size_t)(at - p));
                    copy_value(devpath, sizeof devpath, at + 1,
                               len - (size_t)(at - p) - 1);
                }
            }
            p += len + 1;
        }

        if (action[0]) {
            if (da_queue_push(q, DA_EV_UEVENT, DA_SRC_NETLINK, 0, 0, 0, 0, 0,
                              0, action, devpath, subsystem, driver, modalias,
                              product, NULL, NULL, NULL, 0) != 0) {
                rc = -1;
                break;
            }
            count++;
            if (max_records && count >= max_records) {
                break;
            }
        }
    }

    close(fd);
    return rc;
}

#else /* !__linux__ */

int da_collect_uevent(da_queue *q, uint32_t max_records) {
    (void)q;
    (void)max_records;
    errno = ENOTSUP;
    return -1;
}

#endif
