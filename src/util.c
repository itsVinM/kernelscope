#include "da_util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

void da_buf_init(da_buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void da_buf_free(da_buf *b) {
    free(b->data);
    da_buf_init(b);
}

char *da_buf_detach(da_buf *b) {
    char *data = b->data;
    if (!data) {
        data = da_xmalloc(1);
        data[0] = '\0';
    }
    da_buf_init(b);
    return data;
}

void da_buf_reserve(da_buf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) {
        return;
    }
    size_t cap = b->cap ? b->cap : 64;
    while (cap < b->len + extra + 1) {
        cap *= 2;
    }
    b->data = da_xrealloc(b->data, cap);
    b->cap = cap;
}

void da_buf_append(da_buf *b, const char *data, size_t len) {
    da_buf_reserve(b, len);
    if (len) {
        memcpy(b->data + b->len, data, len);
        b->len += len;
    }
    b->data[b->len] = '\0';
}

void da_buf_puts(da_buf *b, const char *text) {
    da_buf_append(b, text, strlen(text));
}

void da_buf_putc(da_buf *b, char c) {
    da_buf_reserve(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void da_buf_printf(da_buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int need = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (need < 0) {
        va_end(ap);
        return;
    }
    da_buf_reserve(b, (size_t)need);
    vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap);
    b->len += (size_t)need;
    va_end(ap);
}

void *da_xmalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) {
        fprintf(stderr, "driveranalyzer: out of memory\n");
        exit(EXIT_FAILURE);
    }
    return p;
}

void *da_xcalloc(size_t count, size_t size) {
    void *p = calloc(count ? count : 1, size ? size : 1);
    if (!p) {
        fprintf(stderr, "driveranalyzer: out of memory\n");
        exit(EXIT_FAILURE);
    }
    return p;
}

void *da_xrealloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size ? size : 1);
    if (!p) {
        fprintf(stderr, "driveranalyzer: out of memory\n");
        exit(EXIT_FAILURE);
    }
    return p;
}

char *da_xstrdup(const char *text) {
    if (!text) {
        return NULL;
    }
    return da_xstrndup(text, strlen(text));
}

char *da_xstrndup(const char *text, size_t len) {
    char *p = da_xmalloc(len + 1);
    if (len) {
        memcpy(p, text, len);
    }
    p[len] = '\0';
    return p;
}

void da_set_error(char *err, size_t errsz, const char *fmt, ...) {
    if (!err || errsz == 0) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errsz, fmt, ap);
    va_end(ap);
}

const char *da_os_error(int err, char *buf, size_t bufsz) {
    snprintf(buf, bufsz, "%s (os error %d)", strerror(err), err);
    return buf;
}

int da_read_text_file(const char *path, char **out, char *err, size_t errsz) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        char os[256];
        da_set_error(err, errsz, "%s",
                     da_os_error(errno, os, sizeof os));
        return -1;
    }
    da_buf b;
    da_buf_init(&b);
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) {
        da_buf_append(&b, chunk, n);
    }
    if (ferror(f)) {
        char os[256];
        int saved = errno ? errno : EIO;
        fclose(f);
        da_buf_free(&b);
        da_set_error(err, errsz, "%s",
                     da_os_error(saved, os, sizeof os));
        return -1;
    }
    if (fclose(f) != 0) {
        char os[256];
        int saved = errno ? errno : EIO;
        da_buf_free(&b);
        da_set_error(err, errsz, "%s",
                     da_os_error(saved, os, sizeof os));
        return -1;
    }
    *out = da_buf_detach(&b);
    return 0;
}

char *da_path_join(const char *dir, const char *name) {
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    if (dlen == 0) {
        return da_xstrdup(name);
    }
    int slash = dir[dlen - 1] == '/';
    char *path = da_xmalloc(dlen + nlen + (slash ? 1 : 2));
    memcpy(path, dir, dlen);
    if (!slash) {
        path[dlen++] = '/';
    }
    memcpy(path + dlen, name, nlen + 1);
    return path;
}

static void close_fd(int fd) {
    if (fd >= 0) {
        close(fd);
    }
}

int da_run_command(char *const argv[], char **out, char *err, size_t errsz) {
    if (!argv || !argv[0]) {
        da_set_error(err, errsz, "empty command");
        return -1;
    }
    int fds[2];
    if (pipe(fds) != 0) {
        char os[256];
        da_set_error(err, errsz, "%s: %s", argv[0],
                     da_os_error(errno, os, sizeof os));
        return -1;
    }

    posix_spawn_file_actions_t actions;
    int rc = posix_spawn_file_actions_init(&actions);
    if (rc != 0) {
        close_fd(fds[0]);
        close_fd(fds[1]);
        char os[256];
        da_set_error(err, errsz, "%s: %s", argv[0],
                     da_os_error(rc, os, sizeof os));
        return -1;
    }
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                     O_WRONLY, 0);

    pid_t pid = 0;
    rc = posix_spawnp(&pid, argv[0], &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close_fd(fds[1]);
    if (rc != 0) {
        close_fd(fds[0]);
        char os[256];
        da_set_error(err, errsz, "%s: %s", argv[0],
                     da_os_error(rc, os, sizeof os));
        return -1;
    }

    da_buf b;
    da_buf_init(&b);
    char chunk[8192];
    int read_err = 0;
    for (;;) {
        ssize_t n = read(fds[0], chunk, sizeof chunk);
        if (n > 0) {
            da_buf_append(&b, chunk, (size_t)n);
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        read_err = errno ? errno : EIO;
        break;
    }
    close_fd(fds[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    if (read_err) {
        char os[256];
        da_buf_free(&b);
        da_set_error(err, errsz, "%s: read: %s", argv[0],
                     da_os_error(read_err, os, sizeof os));
        return -1;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
        da_buf_free(&b);
        da_set_error(err, errsz, "%s exited with exit status: %d", argv[0],
                     WEXITSTATUS(status));
        return -1;
    }
    if (WIFSIGNALED(status)) {
        da_buf_free(&b);
        da_set_error(err, errsz, "%s exited with signal: %d", argv[0],
                     WTERMSIG(status));
        return -1;
    }
    *out = da_buf_detach(&b);
    return 0;
}

char *da_lines_next(const char **cursor) {
    if (!cursor || !*cursor || **cursor == '\0') {
        return NULL;
    }
    const char *start = *cursor;
    const char *nl = strchr(start, '\n');
    size_t len = nl ? (size_t)(nl - start) : strlen(start);
    if (len > 0 && start[len - 1] == '\r') {
        len--;
    }
    char *line = da_xstrndup(start, len);
    if (nl) {
        *cursor = nl + 1;
    } else {
        *cursor = start + strlen(start);
    }
    return line;
}

int da_is_space(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
           c == '\f';
}

char *da_trim_dup(const char *text) {
    const char *start = text;
    while (*start && da_is_space((unsigned char)*start)) {
        start++;
    }
    const char *end = start + strlen(start);
    while (end > start && da_is_space((unsigned char)end[-1])) {
        end--;
    }
    return da_xstrndup(start, (size_t)(end - start));
}

void da_trim_right(char *text) {
    size_t len = strlen(text);
    while (len > 0 && da_is_space((unsigned char)text[len - 1])) {
        text[--len] = '\0';
    }
}

int da_parse_u64(const char *text, uint64_t *out) {
    if (!text || !*text || text[0] == '-' || text[0] == '+') {
        return -1;
    }
    for (const char *p = text; *p; p++) {
        if (!isdigit((unsigned char)*p)) {
            return -1;
        }
    }
    errno = 0;
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 10);
    if (errno == ERANGE || !end || *end != '\0') {
        return -1;
    }
    *out = (uint64_t)value;
    return 0;
}

int da_parse_u32(const char *text, uint32_t *out) {
    uint64_t value = 0;
    if (da_parse_u64(text, &value) != 0 || value > UINT32_MAX) {
        return -1;
    }
    *out = (uint32_t)value;
    return 0;
}

int da_validate_window(const char *window, char *err, size_t errsz) {
    if (!window || !*window) {
        da_set_error(err, errsz,
                     "analyze: invalid log window '%s': use a number followed "
                     "by m, h, or d (e.g. 1h)",
                     window ? window : "");
        return -1;
    }
    size_t len = strlen(window);
    int ascii = 1;
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)window[i] > 0x7f) {
            ascii = 0;
            break;
        }
    }
    if (!ascii || len < 2) {
        da_set_error(err, errsz,
                     "analyze: invalid log window '%s': use a number followed "
                     "by m, h, or d (e.g. 1h)",
                     window);
        return -1;
    }
    for (size_t i = 0; i + 1 < len; i++) {
        if (window[i] < '0' || window[i] > '9') {
            da_set_error(err, errsz,
                         "analyze: invalid log window '%s': use a number "
                         "followed by m, h, or d (e.g. 1h)",
                         window);
            return -1;
        }
    }
    char unit = window[len - 1];
    if (unit != 'm' && unit != 'h' && unit != 'd') {
        da_set_error(err, errsz,
                     "analyze: invalid log window '%s': use a number followed "
                     "by m, h, or d (e.g. 1h)",
                     window);
        return -1;
    }
    return 0;
}

int da_ascii_contains_ci(const char *haystack, const char *needle) {
    if (!*needle) {
        return 1;
    }
    for (const char *p = haystack; *p; p++) {
        const char *a = p;
        const char *b = needle;
        while (*a && *b &&
               tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            a++;
            b++;
        }
        if (!*b) {
            return 1;
        }
    }
    return 0;
}

int da_is_error_message(const char *message) {
    static const char *const words[] = {"failed", "error", "timeout",
                                        "disconnect", "panic"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        if (da_ascii_contains_ci(message, words[i])) {
            return 1;
        }
    }
    return 0;
}

int64_t da_now_sec(void) {
    time_t now = time(NULL);
    return now < 0 ? 0 : (int64_t)now;
}

void da_format_utc(int64_t ts_ns, char *out, size_t outsz) {
    if (!out || outsz == 0) {
        return;
    }
    if (ts_ns <= 0) {
        out[0] = '\0';
        return;
    }
    int64_t secs = ts_ns / 1000000000;
    int64_t nanos = ts_ns % 1000000000;
    int64_t days = secs / 86400;
    int64_t rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days -= 1;
    }
    int hour = (int)(rem / 3600);
    int minute = (int)((rem % 3600) / 60);
    int second = (int)(rem % 60);

    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t year = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int day = (int)(doy - (153 * mp + 2) / 5 + 1);
    int month = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (month <= 2) {
        year += 1;
    }

    if (nanos == 0) {
        snprintf(out, outsz, "%04lld-%02d-%02dT%02d:%02d:%02dZ",
                 (long long)year, month, day, hour, minute, second);
    } else {
        snprintf(out, outsz, "%04lld-%02d-%02dT%02d:%02d:%02d.%09lldZ",
                 (long long)year, month, day, hour, minute, second,
                 (long long)nanos);
    }
}
