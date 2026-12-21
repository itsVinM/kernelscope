#include "da_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *dup_str(const char *s) {
    if (!s) {
        return NULL;
    }
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (!p) {
        return NULL;
    }
    memcpy(p, s, n);
    return p;
}

void da_queue_init(da_queue *q) {
    memset(q, 0, sizeof *q);
}

void da_queue_free(da_queue *q) {
    if (!q) {
        return;
    }
    for (size_t i = 0; i < q->len; i++) {
        da_owned *e = &q->items[i];
        for (size_t s = 0; s < DA_MAX_STRINGS; s++) {
            free(e->s[s]);
        }
        free(e->blob);
    }
    free(q->items);
    memset(q, 0, sizeof *q);
}

void da_queue_fail(da_queue *q, int err, const char *fmt, ...) {
    if (q->err) {
        return;
    }
    q->err = err ? err : EIO;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(q->errmsg, sizeof q->errmsg, fmt, ap);
    va_end(ap);
}

int da_queue_push(da_queue *q, uint16_t kind, uint16_t source, int64_t ts_ns,
                  uint32_t cpu, uint32_t pid, uint64_t n0, uint64_t n1,
                  uint64_t n2, const char *s0, const char *s1, const char *s2,
                  const char *s3, const char *s4, const char *s5,
                  const char *s6, const char *s7, const void *blob,
                  size_t blob_len) {
    const char *strs[DA_MAX_STRINGS] = {s0, s1, s2, s3, s4, s5, s6, s7};

    if (q->len == q->cap) {
        size_t cap = q->cap ? q->cap * 2 : 64;
        da_owned *items = realloc(q->items, cap * sizeof *items);
        if (!items) {
            errno = ENOMEM;
            return -1;
        }
        q->items = items;
        q->cap = cap;
    }

    da_owned ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind;
    ev.source = source;
    ev.ts_ns = ts_ns;
    ev.cpu = cpu;
    ev.pid = pid;
    ev.n[0] = n0;
    ev.n[1] = n1;
    ev.n[2] = n2;

    for (size_t i = 0; i < DA_MAX_STRINGS; i++) {
        if (strs[i] && strs[i][0]) {
            ev.s[i] = dup_str(strs[i]);
            if (!ev.s[i]) {
                goto oom;
            }
        }
    }
    if (blob && blob_len) {
        ev.blob = malloc(blob_len);
        if (!ev.blob) {
            goto oom;
        }
        memcpy(ev.blob, blob, blob_len);
        ev.blob_len = blob_len;
    }

    q->items[q->len++] = ev;
    return 0;

oom:
    for (size_t i = 0; i < DA_MAX_STRINGS; i++) {
        free(ev.s[i]);
    }
    free(ev.blob);
    errno = ENOMEM;
    return -1;
}

static const unsigned char DUMP_MAGIC[8] = {'D', 'A', 'D', 'U', 'M', 'P',
                                            '0', '1'};
#define DUMP_FORMAT_VERSION 1u

static int write_all(FILE *f, const void *buf, size_t len) {
    return fwrite(buf, 1, len, f) == len ? 0 : -1;
}

static int read_all(FILE *f, void *buf, size_t len) {
    return fread(buf, 1, len, f) == len ? 0 : -1;
}

static int write_str(FILE *f, const char *s) {
    uint32_t len = s ? (uint32_t)strlen(s) : UINT32_MAX;
    if (write_all(f, &len, sizeof len) != 0) {
        return -1;
    }
    if (s && len && write_all(f, s, len) != 0) {
        return -1;
    }
    return 0;
}

static int read_str(FILE *f, char **out) {
    uint32_t len = 0;
    if (read_all(f, &len, sizeof len) != 0) {
        return -1;
    }
    if (len == UINT32_MAX) {
        *out = NULL;
        return 0;
    }
    if (len > (16u << 20)) {
        errno = EINVAL;
        return -1;
    }
    char *s = malloc((size_t)len + 1);
    if (!s) {
        return -1;
    }
    if (len && read_all(f, s, len) != 0) {
        free(s);
        return -1;
    }
    s[len] = '\0';
    *out = s;
    return 0;
}

int da_queue_dump(const da_queue *q, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        return -1;
    }
    uint32_t version = DUMP_FORMAT_VERSION;
    uint32_t count = (uint32_t)q->len;
    uint16_t pad = 0;
    int rc = -1;

    if (write_all(f, DUMP_MAGIC, sizeof DUMP_MAGIC) != 0 ||
        write_all(f, &version, sizeof version) != 0 ||
        write_all(f, &count, sizeof count) != 0) {
        goto done;
    }
    for (size_t i = 0; i < q->len; i++) {
        const da_owned *e = &q->items[i];
        uint64_t blob_len = e->blob_len;
        if (write_all(f, &e->kind, sizeof e->kind) != 0 ||
            write_all(f, &e->source, sizeof e->source) != 0 ||
            write_all(f, &e->flags, sizeof e->flags) != 0 ||
            write_all(f, &pad, sizeof pad) != 0 ||
            write_all(f, &e->ts_ns, sizeof e->ts_ns) != 0 ||
            write_all(f, &e->cpu, sizeof e->cpu) != 0 ||
            write_all(f, &e->pid, sizeof e->pid) != 0 ||
            write_all(f, e->n, sizeof e->n) != 0 ||
            write_all(f, &blob_len, sizeof blob_len) != 0) {
            goto done;
        }
        for (size_t s = 0; s < DA_MAX_STRINGS; s++) {
            if (write_str(f, e->s[s]) != 0) {
                goto done;
            }
        }
        if (blob_len && write_all(f, e->blob, e->blob_len) != 0) {
            goto done;
        }
    }
    if (fflush(f) != 0) {
        goto done;
    }
    rc = 0;
done:
    if (fclose(f) != 0) {
        rc = -1;
    }
    return rc;
}

int da_queue_load(da_queue *q, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    unsigned char magic[8];
    uint32_t version = 0;
    uint32_t count = 0;
    int rc = -1;

    if (read_all(f, magic, sizeof magic) != 0 ||
        memcmp(magic, DUMP_MAGIC, sizeof magic) != 0 ||
        read_all(f, &version, sizeof version) != 0 ||
        version != DUMP_FORMAT_VERSION ||
        read_all(f, &count, sizeof count) != 0) {
        errno = EINVAL;
        goto done;
    }

    for (uint32_t i = 0; i < count; i++) {
        uint16_t kind = 0, source = 0, flags = 0, pad = 0;
        int64_t ts_ns = 0;
        uint32_t cpu = 0, pid = 0;
        uint64_t n[3] = {0, 0, 0};
        uint64_t blob_len = 0;
        char *strs[DA_MAX_STRINGS] = {0};
        uint8_t *blob = NULL;
        int ok = 1;

        if (read_all(f, &kind, sizeof kind) != 0 ||
            read_all(f, &source, sizeof source) != 0 ||
            read_all(f, &flags, sizeof flags) != 0 ||
            read_all(f, &pad, sizeof pad) != 0 ||
            read_all(f, &ts_ns, sizeof ts_ns) != 0 ||
            read_all(f, &cpu, sizeof cpu) != 0 ||
            read_all(f, &pid, sizeof pid) != 0 ||
            read_all(f, n, sizeof n) != 0 ||
            read_all(f, &blob_len, sizeof blob_len) != 0) {
            ok = 0;
        }
        for (size_t s = 0; ok && s < DA_MAX_STRINGS; s++) {
            if (read_str(f, &strs[s]) != 0) {
                ok = 0;
            }
        }
        if (ok && blob_len) {
            if (blob_len > (64u << 20)) {
                errno = EINVAL;
                ok = 0;
            } else {
                blob = malloc((size_t)blob_len);
                if (!blob || read_all(f, blob, (size_t)blob_len) != 0) {
                    ok = 0;
                }
            }
        }
        if (ok) {
            if (da_queue_push(q, kind, source, ts_ns, cpu, pid, n[0], n[1],
                              n[2], strs[0], strs[1], strs[2], strs[3],
                              strs[4], strs[5], strs[6], strs[7], blob,
                              (size_t)blob_len) != 0) {
                ok = 0;
            }
        }
        for (size_t s = 0; s < DA_MAX_STRINGS; s++) {
            free(strs[s]);
        }
        free(blob);
        if (!ok) {
            if (!errno) {
                errno = EINVAL;
            }
            goto done;
        }
    }
    rc = 0;
done:
    if (fclose(f) != 0) {
        rc = -1;
    }
    return rc;
}
