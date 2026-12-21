#include "da_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct da_ctx {
    da_queue q;
};

static void run_collector(da_queue *q, int (*fn)(da_queue *, uint32_t),
                          uint32_t max_records, uint16_t source,
                          const char *label) {
    errno = 0;
    if (fn(q, max_records) != 0) {
        int err = errno ? errno : EIO;
        char msg[256];
        snprintf(msg, sizeof msg, "%s: %s", label, strerror(err));
        /* A source failure is part of the event stream so a dump/replay
         * reproduces the same source_unavailable finding as a live run. */
        da_queue_push(q, DA_EV_SOURCE_ERROR, source, 0, 0, 0, 0, 0, 0, label,
                      msg, NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0);
        da_queue_fail(q, err, "%s", msg);
    }
}

const char *da_version(void) {
    return "0.2.0";
}

uint32_t da_abi_version(void) {
    return DA_ABI_VERSION;
}

size_t da_event_size(void) {
    return sizeof(da_event);
}

size_t da_event_align(void) {
    return _Alignof(da_event);
}

da_ctx *da_open(const da_options *opts) {
    da_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) {
        return NULL;
    }
    da_queue_init(&ctx->q);

    uint32_t sources = (opts && opts->sources) ? opts->sources : DA_SRC_ALL;
    uint32_t max_records = opts ? opts->max_records : 0;

    if (opts && opts->abi_version != 0 && opts->abi_version != DA_ABI_VERSION) {
        da_queue_fail(&ctx->q, EINVAL, "abi version %u != %u",
                      opts->abi_version, DA_ABI_VERSION);
        return ctx;
    }

    if (opts && opts->replay_path) {
        if (da_queue_load(&ctx->q, opts->replay_path) != 0) {
            int err = errno ? errno : EINVAL;
            da_queue_fail(&ctx->q, err, "replay %s: %s", opts->replay_path,
                          strerror(err));
        }
    } else {
        if (sources & DA_SRC_PROC) {
            run_collector(&ctx->q, da_collect_proc_modules, max_records,
                          DA_SRC_PROC, "lsmod");
        }
        if (sources & DA_SRC_SYSFS) {
            run_collector(&ctx->q, da_collect_sysfs_usb, max_records,
                          DA_SRC_SYSFS_USB, "lsusb");
            run_collector(&ctx->q, da_collect_sysfs_pci, max_records,
                          DA_SRC_SYSFS_PCI, "lspci");
        } else {
            if (sources & DA_SRC_SYSFS_USB) {
                run_collector(&ctx->q, da_collect_sysfs_usb, max_records,
                              DA_SRC_SYSFS_USB, "lsusb");
            }
            if (sources & DA_SRC_SYSFS_PCI) {
                run_collector(&ctx->q, da_collect_sysfs_pci, max_records,
                              DA_SRC_SYSFS_PCI, "lspci");
            }
        }
        if (sources & DA_SRC_KMSG) {
            run_collector(&ctx->q, da_collect_kmsg, max_records, DA_SRC_KMSG,
                          "kernel_log");
        }
        if (sources & DA_SRC_NETLINK) {
            run_collector(&ctx->q, da_collect_uevent, max_records,
                          DA_SRC_NETLINK, "uevent");
        }
        if (sources & DA_SRC_UDEV) {
            run_collector(&ctx->q, da_collect_udev, max_records, DA_SRC_UDEV,
                          "udev");
        }
        if (sources & DA_SRC_EBPF) {
            run_collector(&ctx->q, da_collect_ebpf, max_records, DA_SRC_EBPF,
                          "ebpf");
        }
    }

    if (opts && opts->dump_path && ctx->q.len > 0) {
        if (da_queue_dump(&ctx->q, opts->dump_path) != 0) {
            int err = errno ? errno : EIO;
            if (!ctx->q.err) {
                ctx->q.err = err;
                snprintf(ctx->q.errmsg, sizeof ctx->q.errmsg, "dump %s: %s",
                         opts->dump_path, strerror(err));
            }
        }
    }
    return ctx;
}

int da_next(da_ctx *ctx, da_event *out) {
    if (!ctx || !out) {
        errno = EINVAL;
        return DA_ERR;
    }
    if (ctx->q.pos >= ctx->q.len) {
        if (ctx->q.err) {
            errno = ctx->q.err;
            return DA_ERR;
        }
        return DA_EOF;
    }
    const da_owned *e = &ctx->q.items[ctx->q.pos++];
    memset(out, 0, sizeof *out);
    out->abi_version = DA_ABI_VERSION;
    out->kind = e->kind;
    out->source = e->source;
    out->flags = e->flags;
    out->ts_ns = e->ts_ns;
    out->cpu = e->cpu;
    out->pid = e->pid;
    out->n0 = e->n[0];
    out->n1 = e->n[1];
    out->n2 = e->n[2];
    for (size_t i = 0; i < DA_MAX_STRINGS; i++) {
        const char *s = e->s[i] ? e->s[i] : "";
        out->s[i].ptr = s;
        out->s[i].len = strlen(s);
    }
    out->blob = e->blob;
    out->blob_len = e->blob_len;
    return DA_OK;
}

int da_errno(const da_ctx *ctx) {
    return ctx ? ctx->q.err : EINVAL;
}

const char *da_errmsg(const da_ctx *ctx) {
    if (!ctx) {
        return "null context";
    }
    if (ctx->q.errmsg[0]) {
        return ctx->q.errmsg;
    }
    return ctx->q.err ? strerror(ctx->q.err) : "";
}

void da_close(da_ctx *ctx) {
    if (!ctx) {
        return;
    }
    da_queue_free(&ctx->q);
    free(ctx);
}
