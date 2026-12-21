#include "da_engine.h"

#include "da_util.h"
#include "engine_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct da_native_event {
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
};

static const char *native_str(const da_native_event *e, size_t index) {
    return index < DA_MAX_STRINGS && e->s[index] ? e->s[index] : "";
}

static char *native_trim_range(const char *start, size_t len) {
    const char *s = start;
    const char *e = start + len;
    while (s < e && da_is_space((unsigned char)*s)) {
        s++;
    }
    while (e > s && da_is_space((unsigned char)e[-1])) {
        e--;
    }
    return da_xstrndup(s, (size_t)(e - s));
}

static void native_event_free(da_native_event *e) {
    for (size_t i = 0; i < DA_MAX_STRINGS; i++) {
        free(e->s[i]);
    }
    free(e->blob);
    memset(e, 0, sizeof *e);
}

static void native_events_free(da_native_event *events, size_t len) {
    for (size_t i = 0; i < len; i++) {
        native_event_free(&events[i]);
    }
    free(events);
}

static da_native_event native_event_copy(const da_event *raw) {
    da_native_event e;
    memset(&e, 0, sizeof e);
    e.kind = raw->kind;
    e.source = raw->source;
    e.flags = raw->flags;
    e.ts_ns = raw->ts_ns;
    e.cpu = raw->cpu;
    e.pid = raw->pid;
    e.n[0] = raw->n0;
    e.n[1] = raw->n1;
    e.n[2] = raw->n2;
    for (size_t i = 0; i < DA_MAX_STRINGS; i++) {
        const char *ptr = raw->s[i].ptr ? raw->s[i].ptr : "";
        e.s[i] = da_xstrndup(ptr, raw->s[i].len);
    }
    if (raw->blob && raw->blob_len) {
        e.blob = da_xmalloc(raw->blob_len);
        memcpy(e.blob, raw->blob, raw->blob_len);
        e.blob_len = raw->blob_len;
    }
    return e;
}

static void collector_error(const da_ctx *ctx, char *err, size_t errsz) {
    int code = da_errno(ctx);
    const char *message = da_errmsg(ctx);
    if (message && *message) {
        da_set_error(err, errsz,
                     "analyze: native collector: collector error (errno %d): %s",
                     code, message);
    } else {
        da_set_error(err, errsz,
                     "analyze: native collector: collector error (errno %d)",
                     code);
    }
}

static int drain_collector(da_ctx *ctx, da_native_event **events, size_t *len,
                           size_t *cap, char *err, size_t errsz) {
    da_event raw;
    int failure = 0;
    for (;;) {
        int rc = da_next(ctx, &raw);
        if (rc == DA_OK) {
            da_native_event event = native_event_copy(&raw);
            DA_VEC_PUSH(*events, *len, *cap, da_native_event, event);
            continue;
        }
        if (rc == DA_EOF) {
            break;
        }
        failure = 1;
        break;
    }
    /* A trailing error after partial output is a short read, not an
     * unavailable source. Only an empty stream is a hard source failure. */
    if (*len == 0 && failure) {
        collector_error(ctx, err, errsz);
        native_events_free(*events, *len);
        *events = NULL;
        *len = 0;
        *cap = 0;
        return -1;
    }
    return 0;
}

void da_native_cache_free(da_analyzer *a) {
    if (!a) {
        return;
    }
    native_events_free(a->native_cache, a->native_cache_len);
    a->native_cache = NULL;
    a->native_cache_len = 0;
    a->native_cache_cap = 0;
    DA_CLEAR_BIT(a->flags, DA_ANALYZER_FLAG_CACHE_LOADED);
}

static int open_and_drain(const da_options *options, da_native_event **events,
                          size_t *len, size_t *cap, char *err, size_t errsz) {
    da_ctx *ctx = da_open(options);
    if (!ctx) {
        da_set_error(err, errsz,
                     "analyze: native collector: failed to open collector: "
                     "da_open returned null");
        return -1;
    }
    int rc = drain_collector(ctx, events, len, cap, err, errsz);
    da_close(ctx);
    return rc;
}

static int ensure_cache(da_analyzer *a, char *err, size_t errsz) {
    if (DA_HAS_BIT(a->flags, DA_ANALYZER_FLAG_CACHE_LOADED)) {
        return 0;
    }
    da_options options;
    memset(&options, 0, sizeof options);
    options.abi_version = DA_ABI_VERSION;
    if (a->replay) {
        options.replay_path = a->replay;
    } else {
        options.sources = DA_SRC_PROC | DA_SRC_SYSFS_USB | DA_SRC_SYSFS_PCI |
                          DA_SRC_KMSG;
        options.dump_path = a->dump;
    }
    da_native_event *events = NULL;
    size_t len = 0;
    size_t cap = 0;
    if (open_and_drain(&options, &events, &len, &cap, err, errsz) != 0) {
        return -1;
    }
    a->native_cache = events;
    a->native_cache_len = len;
    a->native_cache_cap = cap;
    DA_SET_BIT(a->flags, DA_ANALYZER_FLAG_CACHE_LOADED);
    return 0;
}

static void append_used_by(da_module_info *module, const char *list) {
    const char *p = list ? list : "";
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char *name = native_trim_range(p, len);
        if (*name) {
            DA_VEC_PUSH(module->used_by, module->used_by_len,
                        module->used_by_cap, char *, name);
        } else {
            free(name);
        }
        if (!comma) {
            break;
        }
        p = comma + 1;
    }
}

static char *non_empty_dup(const char *text) {
    return text && *text ? da_xstrdup(text) : NULL;
}

static int map_events(da_source_key key, const da_native_event *events,
                      size_t len, da_snapshot *snap) {
    for (size_t i = 0; i < len; i++) {
        const da_native_event *e = &events[i];
        if (key == DA_KEY_MODULES && e->kind == DA_EV_MODULE) {
            da_module_info module;
            memset(&module, 0, sizeof module);
            module.name = da_xstrdup(native_str(e, 0));
            module.size = e->n[0];
            module.refs = e->n[1] > UINT32_MAX ? UINT32_MAX : (uint32_t)e->n[1];
            append_used_by(&module, native_str(e, 1));
            da_snapshot_push_module(snap, module);
        } else if (key == DA_KEY_USB && e->kind == DA_EV_USB_DEVICE) {
            da_driver_binding binding;
            memset(&binding, 0, sizeof binding);
            binding.object = da_xstrdup(native_str(e, 0));
            binding.bus = da_xstrdup(*native_str(e, 1) ? native_str(e, 1)
                                                       : "usb");
            binding.class_name = da_xstrdup("usb");
            binding.driver = da_xstrdup(*native_str(e, 2) ? native_str(e, 2)
                                                          : "unknown");
            binding.vendor_id = non_empty_dup(native_str(e, 3));
            binding.product_id = non_empty_dup(native_str(e, 4));
            binding.product_name = non_empty_dup(native_str(e, 5));
            da_snapshot_push_binding(snap, binding);
        } else if (key == DA_KEY_PCI && e->kind == DA_EV_PCI_DEVICE) {
            da_driver_binding binding;
            memset(&binding, 0, sizeof binding);
            binding.object = da_xstrdup(native_str(e, 0));
            binding.bus = da_xstrdup(*native_str(e, 1) ? native_str(e, 1)
                                                       : "pci");
            const char *class_name = native_str(e, 5);
            const char *class_id = native_str(e, 6);
            binding.class_name =
                da_xstrdup(*class_name ? class_name
                                       : (*class_id ? class_id : "pci"));
            binding.driver = da_xstrdup(*native_str(e, 2) ? native_str(e, 2)
                                                          : "unknown");
            binding.vendor_id = non_empty_dup(native_str(e, 3));
            binding.product_id = non_empty_dup(native_str(e, 4));
            da_snapshot_push_binding(snap, binding);
        } else if (key == DA_KEY_KERNEL_LOG && e->kind == DA_EV_KERNEL_LOG) {
            da_log_record record;
            memset(&record, 0, sizeof record);
            char timestamp[64];
            da_format_utc(e->ts_ns, timestamp, sizeof timestamp);
            record.timestamp = da_xstrdup(timestamp);
            record.process = da_xstrdup(*native_str(e, 3) ? native_str(e, 3)
                                                          : "kernel");
            record.subsystem = da_xstrdup(*native_str(e, 1) ? native_str(e, 1)
                                                            : "kernel");
            record.category = da_xstrdup(*native_str(e, 2) ? native_str(e, 2)
                                                           : "kmsg");
            record.message = da_xstrdup(native_str(e, 0));
            da_snapshot_push_log(snap, record);
        }
    }
    return 0;
}

static int collect_one(da_source_key key, const da_native_event *events,
                       size_t len, da_snapshot *snap, char *err,
                       size_t errsz) {
    uint16_t bit = (uint16_t)da_source_key_source_bit(key);
    for (size_t i = 0; i < len; i++) {
        const da_native_event *e = &events[i];
        if (e->kind == DA_EV_SOURCE_ERROR && e->source == bit) {
            const char *message = native_str(e, 1);
            if (!*message) {
                message = native_str(e, 0);
            }
            da_set_error(err, errsz, "analyze: native collector: %s", message);
            return -1;
        }
    }
    return map_events(key, events, len, snap);
}

int da_native_collect_source(da_analyzer *a, da_source_key key,
                             da_snapshot *snap, char *err, size_t errsz) {
    if (a->replay || a->dump) {
        if (ensure_cache(a, err, errsz) != 0) {
            return -1;
        }
        return collect_one(key, a->native_cache, a->native_cache_len, snap, err,
                           errsz);
    }

    da_options options;
    memset(&options, 0, sizeof options);
    options.abi_version = DA_ABI_VERSION;
    options.sources = da_source_key_source_bit(key);
    da_native_event *events = NULL;
    size_t len = 0;
    size_t cap = 0;
    if (open_and_drain(&options, &events, &len, &cap, err, errsz) != 0) {
        return -1;
    }
    int rc = collect_one(key, events, len, snap, err, errsz);
    native_events_free(events, len);
    return rc;
}
