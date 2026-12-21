/*
 * da_collector.h - stable C ABI for the driveranalyzer native collector.
 *
 * This header is the contract between the C collection layer (sysfs, procfs,
 * /dev/kmsg, netlink, libudev, eBPF) and the Rust analysis engine. Keep it
 * POD-only: no pointers owned by the collector escape a `da_next` call, and
 * every string is a (pointer, length) pair borrowed until the next call.
 *
 * String slots are positional and depend on `kind`:
 *
 *   DA_EV_MODULE        s0 name          s1 used_by (comma separated)
 *   DA_EV_USB_DEVICE    s0 object        s1 "usb"   s2 driver
 *                       s3 vendor id     s4 product id
 *                       s5 product name  s6 manufacturer
 *   DA_EV_PCI_DEVICE    s0 object (BDF)  s1 "pci"   s2 driver
 *                       s3 vendor id     s4 device id
 *                       s5 class name    s6 class id (hex)
 *   DA_EV_KERNEL_LOG    s0 message       s1 subsystem
 *                       s2 "kmsg"        s3 "kernel"
 *   DA_EV_UEVENT        s0 action        s1 devpath  s2 subsystem
 *                       s3 driver        s4 modalias s5 product
 *   DA_EV_PROBE_FAILURE s0 driver        s1 device   s2 bus
 *   DA_EV_LOCK_CONTENTION s0 lock        s1 caller   s2 stack (symbolized)
 *   DA_EV_MODULE_LOAD   s0 name          s1 taint
 *   DA_EV_SOURCE_ERROR  s0 source label  s1 error message
 *
 * Numeric slots:
 *   DA_EV_MODULE        n0 size          n1 refs
 *   DA_EV_USB_DEVICE    n0 busnum        n1 devnum
 *   DA_EV_PCI_DEVICE    n0 domain        n1 bus      n2 slot/function
 *   DA_EV_KERNEL_LOG    n0 priority      n1 seq
 *   DA_EV_LOCK_CONTENTION n0 wait_ns
 */
#ifndef DA_COLLECTOR_H
#define DA_COLLECTOR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DA_ABI_VERSION 1u
#define DA_MAX_STRINGS 8

/* Return codes for da_next(). */
#define DA_OK 0
#define DA_EOF 1
#define DA_ERR (-1)

/* Source bitmask for da_options.sources. */
enum {
    DA_SRC_PROC      = 1u << 0,
    DA_SRC_SYSFS     = 1u << 1, /* both USB and PCI */
    DA_SRC_KMSG      = 1u << 2,
    DA_SRC_NETLINK   = 1u << 3,
    DA_SRC_UDEV      = 1u << 4,
    DA_SRC_EBPF      = 1u << 5,
    DA_SRC_SYSFS_USB = 1u << 6,
    DA_SRC_SYSFS_PCI = 1u << 7,
    DA_SRC_ALL       = 0xffu
};

typedef enum da_event_kind {
    DA_EV_UNKNOWN = 0,
    DA_EV_MODULE = 1,
    DA_EV_USB_DEVICE = 2,
    DA_EV_PCI_DEVICE = 3,
    DA_EV_KERNEL_LOG = 4,
    DA_EV_UEVENT = 5,
    DA_EV_PROBE_FAILURE = 6,
    DA_EV_LOCK_CONTENTION = 7,
    DA_EV_MODULE_LOAD = 8,
    DA_EV_SOURCE_ERROR = 9
} da_event_kind;

/* Borrowed string slice. Valid until the next da_next() on the same context. */
typedef struct da_str {
    const char *ptr;
    size_t len;
} da_str;

typedef struct da_event {
    uint32_t abi_version;
    uint16_t kind;   /* da_event_kind */
    uint16_t source; /* one DA_SRC_* bit */
    uint16_t flags;
    uint16_t reserved;
    int64_t ts_ns;   /* wall clock, nanoseconds since the Unix epoch */
    uint32_t cpu;
    uint32_t pid;
    uint64_t n0;
    uint64_t n1;
    uint64_t n2;
    da_str s[DA_MAX_STRINGS];
    const uint8_t *blob; /* borrowed, opaque payload (e.g. raw stack) */
    size_t blob_len;
} da_event;

typedef struct da_options {
    uint32_t abi_version;    /* must be DA_ABI_VERSION */
    uint32_t sources;        /* DA_SRC_* bitmask, 0 means DA_SRC_ALL */
    const char *replay_path; /* non-NULL: replay a dump instead of collecting */
    const char *dump_path;   /* non-NULL: write collected events to a dump */
    uint32_t max_records;    /* 0 means the collector default */
} da_options;

typedef struct da_ctx da_ctx;

const char *da_version(void);
uint32_t da_abi_version(void);
size_t da_event_size(void);
size_t da_event_align(void);

/* Returns NULL only on allocation failure; otherwise inspect da_next(). */
da_ctx *da_open(const da_options *opts);

/* 1 event (DA_OK), end of stream (DA_EOF), or DA_ERR with errno set. */
int da_next(da_ctx *ctx, da_event *out);

int da_errno(const da_ctx *ctx);
const char *da_errmsg(const da_ctx *ctx);
void da_close(da_ctx *ctx);

#ifdef __cplusplus
}
#endif

#endif /* DA_COLLECTOR_H */
