#ifndef DA_INTERNAL_H
#define DA_INTERNAL_H

#include "da_collector.h"

#include <stdint.h>
#include <stddef.h>

/* Owned copy of one event; the ABI struct is rebuilt with borrowed slices. */
typedef struct da_owned {
    uint16_t kind;
    uint16_t source;
    uint16_t flags;
    int64_t ts_ns;
    uint32_t cpu;
    uint32_t pid;
    uint64_t n[3];
    char *s[DA_MAX_STRINGS];
    uint8_t *blob;
    size_t blob_len;
} da_owned;

typedef struct da_queue {
    da_owned *items;
    size_t len;
    size_t cap;
    size_t pos;
    int err; /* first errno-style error, 0 if none */
    char errmsg[256];
} da_queue;

void da_queue_init(da_queue *q);
void da_queue_free(da_queue *q);

/* Copies all strings and the blob; returns 0 on success, -1 on OOM. */
int da_queue_push(da_queue *q, uint16_t kind, uint16_t source, int64_t ts_ns,
                  uint32_t cpu, uint32_t pid, uint64_t n0, uint64_t n1,
                  uint64_t n2, const char *s0, const char *s1, const char *s2,
                  const char *s3, const char *s4, const char *s5,
                  const char *s6, const char *s7, const void *blob,
                  size_t blob_len);

void da_queue_fail(da_queue *q, int err, const char *fmt, ...);

int da_queue_dump(const da_queue *q, const char *path);
int da_queue_load(da_queue *q, const char *path);

/* Collectors return 0 on success and -1 with errno set on failure. */
int da_collect_proc_modules(da_queue *q, uint32_t max_records);
int da_collect_sysfs_usb(da_queue *q, uint32_t max_records);
int da_collect_sysfs_pci(da_queue *q, uint32_t max_records);
int da_collect_kmsg(da_queue *q, uint32_t max_records);
int da_collect_uevent(da_queue *q, uint32_t max_records);
int da_collect_udev(da_queue *q, uint32_t max_records);
int da_collect_ebpf(da_queue *q, uint32_t max_records);

#endif /* DA_INTERNAL_H */
