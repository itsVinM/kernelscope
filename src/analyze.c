#include "da_engine.h"

#include "da_util.h"
#include "engine_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char LSMOD_MOCK[] =
    "Module                  Size  Used by\n"
    "usbcore               356352  1 xhci_hcd\n"
    "xhci_hcd              278528  0\n"
    "i2c_i801               24576  0\n";

static const char LSUSB_MOCK[] =
    "Bus 001 Device 001: ID 1d6b:0002 Linux Foundation 2.0 root hub\n"
    "Bus 001 Device 003: ID 1234:5678 ScopeBridge Lab Interface\n";

static const char LSPCI_MOCK[] =
    "0000:00:14.0 USB controller [0c03]: Intel Corporation Sunrise Point-LP "
    "USB 3.0 xHCI Controller [8086:9ded]\n"
    "\tKernel driver in use: xhci_hcd\n"
    "0000:00:1f.6 Ethernet controller [0200]: Intel Corporation Ethernet "
    "Connection I219-V [8086:1570]\n"
    "\tKernel driver in use: e1000e\n"
    "0000:01:00.0 VGA compatible controller [0300]: NVIDIA Corporation "
    "TU117M [10de:1f91]\n";

static const char DMESG_MOCK[] =
    "[Mon Nov 28 10:12:00 2026] usb 1-1: driver failed to bind\n"
    "[Mon Nov 28 10:12:05 2026] usb 1-1: new device detected\n";

void da_snapshot_push_source(da_snapshot *snap, da_source_status item) {
    DA_VEC_PUSH(snap->sources, snap->sources_len, snap->sources_cap,
                da_source_status, item);
}

void da_snapshot_push_module(da_snapshot *snap, da_module_info item) {
    DA_VEC_PUSH(snap->modules, snap->modules_len, snap->modules_cap,
                da_module_info, item);
}

void da_snapshot_push_binding(da_snapshot *snap, da_driver_binding item) {
    DA_VEC_PUSH(snap->bindings, snap->bindings_len, snap->bindings_cap,
                da_driver_binding, item);
}

void da_snapshot_push_log(da_snapshot *snap, da_log_record item) {
    DA_VEC_PUSH(snap->logs, snap->logs_len, snap->logs_cap, da_log_record,
                item);
}

void da_snapshot_push_finding(da_snapshot *snap, da_finding item) {
    DA_VEC_PUSH(snap->findings, snap->findings_len, snap->findings_cap,
                da_finding, item);
}

static void module_free(da_module_info *m) {
    if (!m) {
        return;
    }
    free(m->name);
    for (size_t i = 0; i < m->used_by_len; i++) {
        free(m->used_by[i]);
    }
    free(m->used_by);
    memset(m, 0, sizeof *m);
}

static void binding_free(da_driver_binding *b) {
    if (!b) {
        return;
    }
    free(b->object);
    free(b->bus);
    free(b->class_name);
    free(b->driver);
    free(b->vendor_id);
    free(b->product_id);
    free(b->product_name);
    memset(b, 0, sizeof *b);
}

static void log_record_free(da_log_record *r) {
    if (!r) {
        return;
    }
    free(r->timestamp);
    free(r->process);
    free(r->subsystem);
    free(r->category);
    free(r->message);
    memset(r, 0, sizeof *r);
}

static void finding_free(da_finding *f) {
    if (!f) {
        return;
    }
    free(f->code);
    free(f->target);
    free(f->message);
    memset(f, 0, sizeof *f);
}

static void graph_free(da_graph *g) {
    if (!g) {
        return;
    }
    for (size_t i = 0; i < g->nodes_len; i++) {
        da_graph_node *n = &g->nodes[i];
        free(n->id);
        free(n->label);
        for (size_t j = 0; j < n->attr_len; j++) {
            free(n->attr_keys[j]);
            free(n->attr_values[j]);
        }
        free(n->attr_keys);
        free(n->attr_values);
    }
    for (size_t i = 0; i < g->edges_len; i++) {
        free(g->edges[i].from);
        free(g->edges[i].to);
    }
    free(g->nodes);
    free(g->edges);
    memset(g, 0, sizeof *g);
}

void da_snapshot_free(da_snapshot *snap) {
    if (!snap) {
        return;
    }
    free(snap->host);
    free(snap->window);
    for (size_t i = 0; i < snap->sources_len; i++) {
        free(snap->sources[i].name);
        free(snap->sources[i].command);
        free(snap->sources[i].error);
    }
    for (size_t i = 0; i < snap->modules_len; i++) {
        module_free(&snap->modules[i]);
    }
    for (size_t i = 0; i < snap->bindings_len; i++) {
        binding_free(&snap->bindings[i]);
    }
    for (size_t i = 0; i < snap->logs_len; i++) {
        log_record_free(&snap->logs[i]);
    }
    for (size_t i = 0; i < snap->findings_len; i++) {
        finding_free(&snap->findings[i]);
    }
    free(snap->sources);
    free(snap->modules);
    free(snap->bindings);
    free(snap->logs);
    free(snap->findings);
    graph_free(&snap->graph);
    memset(snap, 0, sizeof *snap);
}

const char *da_platform_name(da_platform platform) {
#define DA_PLATFORM_NAME_CASE(name, text)                                      \
    case name:                                                                 \
        return text;
    switch (platform) { DA_PLATFORM_LIST(DA_PLATFORM_NAME_CASE) }
#undef DA_PLATFORM_NAME_CASE
    return "linux";
}

const char *da_source_key_name(da_source_key key) {
#define DA_SOURCE_KEY_NAME_CASE(name, index, source_bit, label)                \
    case name:                                                                 \
        return label;
    switch (key) { DA_SOURCE_KEY_LIST(DA_SOURCE_KEY_NAME_CASE) }
#undef DA_SOURCE_KEY_NAME_CASE
    return "unknown";
}

uint32_t da_source_key_source_bit(da_source_key key) {
#define DA_SOURCE_KEY_BIT_CASE(name, index, source_bit, label)                 \
    case name:                                                                 \
        return source_bit;
    switch (key) { DA_SOURCE_KEY_LIST(DA_SOURCE_KEY_BIT_CASE) }
#undef DA_SOURCE_KEY_BIT_CASE
    return 0;
}

const char *da_severity_name(da_severity severity) {
#define DA_SEVERITY_NAME_CASE(name, text)                                      \
    case name:                                                                 \
        return text;
    switch (severity) { DA_SEVERITY_LIST(DA_SEVERITY_NAME_CASE) }
#undef DA_SEVERITY_NAME_CASE
    return "info";
}

static const char *severity_level(da_severity severity) {
#define DA_SEVERITY_LEVEL_CASE(name, text)                                     \
    case name:                                                                 \
        return text;
    switch (severity) { DA_SEVERITY_LEVEL_LIST(DA_SEVERITY_LEVEL_CASE) }
#undef DA_SEVERITY_LEVEL_CASE
    return "info";
}

static const char *node_kind_name(da_node_kind kind) {
#define DA_NODE_KIND_NAME_CASE(name, text)                                     \
    case name:                                                                 \
        return text;
    switch (kind) { DA_NODE_KIND_LIST(DA_NODE_KIND_NAME_CASE) }
#undef DA_NODE_KIND_NAME_CASE
    return "module";
}

static const char *edge_kind_name(da_edge_kind kind) {
#define DA_EDGE_KIND_NAME_CASE(name, text)                                     \
    case name:                                                                 \
        return text;
    switch (kind) { DA_EDGE_KIND_LIST(DA_EDGE_KIND_NAME_CASE) }
#undef DA_EDGE_KIND_NAME_CASE
    return "binds";
}

const char *da_instrument_kind_name(da_instrument_kind kind) {
#define DA_INSTRUMENT_NAME_CASE(name, text)                                    \
    case name:                                                                 \
        return text;
    switch (kind) { DA_INSTRUMENT_KIND_LIST(DA_INSTRUMENT_NAME_CASE) }
#undef DA_INSTRUMENT_NAME_CASE
    return "analyze";
}

void da_log_event_vec_init(da_log_event_vec *v) {
    memset(v, 0, sizeof *v);
}

void da_log_event_vec_free(da_log_event_vec *v) {
    if (!v) {
        return;
    }
    for (size_t i = 0; i < v->len; i++) {
        free(v->items[i].level);
        free(v->items[i].target);
        free(v->items[i].op);
        free(v->items[i].message);
    }
    free(v->items);
    memset(v, 0, sizeof *v);
}

static void log_event_push_ts(da_log_event_vec *v, uint64_t ts,
                              const char *level, const char *target,
                              const char *op, const char *message) {
    da_log_event e;
    memset(&e, 0, sizeof e);
    e.ts = ts;
    e.level = da_xstrdup(level ? level : "");
    e.target = da_xstrdup(target ? target : "");
    e.op = da_xstrdup(op ? op : "");
    e.message = da_xstrdup(message ? message : "");
    DA_VEC_PUSH(v->items, v->len, v->cap, da_log_event, e);
}

void da_log_event_vec_push(da_log_event_vec *v, const char *level,
                           const char *target, const char *op,
                           const char *message) {
    log_event_push_ts(v, (uint64_t)da_now_sec(), level, target, op, message);
}

void da_log_event_vec_copy(da_log_event_vec *dst,
                           const da_log_event_vec *src) {
    for (size_t i = 0; i < src->len; i++) {
        const da_log_event *e = &src->items[i];
        log_event_push_ts(dst, e->ts, e->level, e->target, e->op, e->message);
    }
}

void da_finding_logs(const char *target, const char *op,
                     const da_finding *findings, size_t findings_len,
                     da_log_event_vec *out) {
    size_t count = DA_MIN(findings_len, (size_t)20);
    for (size_t i = 0; i < count; i++) {
        da_log_event_vec_push(out, severity_level(findings[i].severity), target,
                              op, findings[i].message);
    }
}

static char *source_key_command(da_source_key key, da_platform platform,
                                const char *container) {
    const char *name = container ? container : "<container>";
    da_buf b;
    da_buf_init(&b);
    if (key == DA_KEY_MODULES) {
        if (platform == DA_PLATFORM_CONTAINER) {
            da_buf_printf(&b, "docker exec %s cat /proc/modules", name);
        } else {
            da_buf_puts(&b, "lsmod");
        }
    } else if (key == DA_KEY_USB) {
        if (platform == DA_PLATFORM_CONTAINER) {
            da_buf_printf(&b, "docker exec %s cat /proc/bus/usb/devices",
                          name);
        } else {
            da_buf_puts(&b, "lsusb");
        }
    } else if (key == DA_KEY_PCI) {
        da_buf_puts(&b, "lspci -Dnnk");
    } else {
        if (platform == DA_PLATFORM_CONTAINER) {
            da_buf_printf(&b, "docker exec %s dmesg -T", name);
        } else {
            da_buf_puts(&b, "dmesg -T");
        }
    }
    return da_buf_detach(&b);
}

da_value *da_sources_list_value(da_platform platform, const char *container) {
    da_value *array = da_v_array();
    da_source_mask mask = DA_SOURCE_MASK_FOR(platform);
    for (uint32_t bits = mask; bits; bits &= bits - 1u) {
        uint32_t index = DA_CTZ(bits);
        da_source_key key = (da_source_key)index;
        char *command = source_key_command(key, platform, container);
        da_value *item = da_v_object();
        da_v_obj_set_str(item, "name", da_source_key_name(key));
        da_v_obj_set_str(item, "command", command);
        da_v_obj_set_bool(item, "ok", 1);
        da_v_obj_set_uint(item, "records", 0);
        da_v_arr_push(array, item);
        free(command);
    }
    return array;
}

static int str_starts_with(const char *text, const char *prefix) {
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

static char *trim_range_dup(const char *start, size_t len) {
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

static int range_is_hex(const char *start, size_t len) {
    const char *s = start;
    const char *e = start + len;
    while (s < e && da_is_space((unsigned char)*s)) {
        s++;
    }
    while (e > s && da_is_space((unsigned char)e[-1])) {
        e--;
    }
    if (s == e) {
        return 0;
    }
    for (const char *p = s; p < e; p++) {
        if (!isxdigit((unsigned char)*p)) {
            return 0;
        }
    }
    return 1;
}

int da_parse_modules(const char *text, da_snapshot *snap) {
    const char *cursor = text;
    char *line = NULL;
    while ((line = da_lines_next(&cursor)) != NULL) {
        char *save = NULL;
        char *t0 = strtok_r(line, " \t\r\n\v\f", &save);
        if (!t0 || strcmp(t0, "Module") == 0) {
            free(line);
            continue;
        }
        char *t1 = strtok_r(NULL, " \t\r\n\v\f", &save);
        char *t2 = strtok_r(NULL, " \t\r\n\v\f", &save);
        if (!t1 || !t2) {
            free(line);
            continue;
        }
        uint64_t size = 0;
        uint32_t refs = 0;
        if (da_parse_u64(t1, &size) != 0 || da_parse_u32(t2, &refs) != 0) {
            free(line);
            continue;
        }
        da_module_info module;
        memset(&module, 0, sizeof module);
        module.name = da_xstrdup(t0);
        module.size = size;
        module.refs = refs;
        for (char *tok = strtok_r(NULL, " \t\r\n\v\f", &save); tok;
             tok = strtok_r(NULL, " \t\r\n\v\f", &save)) {
            if (strcmp(tok, "-") == 0 || strcmp(tok, "Live") == 0 ||
                str_starts_with(tok, "0x")) {
                continue;
            }
            char *piece = tok;
            while (piece && *piece) {
                char *comma = strchr(piece, ',');
                if (comma) {
                    *comma = '\0';
                }
                if (*piece) {
                    DA_VEC_PUSH(module.used_by, module.used_by_len,
                                module.used_by_cap, char *,
                                da_xstrdup(piece));
                }
                piece = comma ? comma + 1 : NULL;
            }
        }
        da_snapshot_push_module(snap, module);
        free(line);
    }
    return 0;
}

int da_parse_lsusb(const char *text, da_snapshot *snap) {
    const char *cursor = text;
    char *line = NULL;
    while ((line = da_lines_next(&cursor)) != NULL) {
        const char *idpos = strstr(line, "ID ");
        if (!idpos) {
            free(line);
            continue;
        }
        const char *tail = idpos + 3;
        const char *token = tail;
        while (*token && da_is_space((unsigned char)*token)) {
            token++;
        }
        const char *token_end = token;
        while (*token_end && !da_is_space((unsigned char)*token_end)) {
            token_end++;
        }
        if (token_end == token) {
            free(line);
            continue;
        }
        const char *colon = memchr(token, ':', (size_t)(token_end - token));
        if (!colon) {
            free(line);
            continue;
        }
        const char *space = strchr(tail, ' ');
        char *product_name = space ? da_trim_dup(space + 1) : NULL;
        da_driver_binding binding;
        memset(&binding, 0, sizeof binding);
        binding.object = da_trim_dup(line);
        binding.bus = da_xstrdup("usb");
        binding.class_name = da_xstrdup("usb");
        binding.driver = da_xstrdup("not reported");
        binding.vendor_id = da_xstrndup(token, (size_t)(colon - token));
        binding.product_id =
            da_xstrndup(colon + 1, (size_t)(token_end - colon - 1));
        binding.product_name = product_name;
        da_snapshot_push_binding(snap, binding);
        free(line);
    }
    return 0;
}

static char *kv_value(const char *line, const char *key) {
    const char *idx = strstr(line, key);
    if (!idx) {
        return NULL;
    }
    const char *rest = idx + strlen(key);
    while (*rest && da_is_space((unsigned char)*rest)) {
        rest++;
    }
    const char *end = rest;
    while (*end && !da_is_space((unsigned char)*end)) {
        end++;
    }
    if (end == rest) {
        return NULL;
    }
    return da_xstrndup(rest, (size_t)(end - rest));
}

int da_parse_usb_devices_proc(const char *text, da_snapshot *snap) {
    const char *cursor = text;
    char *line = NULL;
    da_driver_binding current;
    memset(&current, 0, sizeof current);
    int has_current = 0;
    while ((line = da_lines_next(&cursor)) != NULL) {
        if (str_starts_with(line, "T:")) {
            if (has_current) {
                da_snapshot_push_binding(snap, current);
                memset(&current, 0, sizeof current);
            }
            char *bus = kv_value(line, "Bus=");
            char *dev = kv_value(line, "Dev#=");
            da_buf object;
            da_buf_init(&object);
            da_buf_printf(&object, "Bus %s Device %s", bus ? bus : "?",
                          dev ? dev : "?");
            free(bus);
            free(dev);
            current.object = da_buf_detach(&object);
            current.bus = da_xstrdup("usb");
            current.class_name = da_xstrdup("usb");
            current.driver = da_xstrdup("not reported");
            has_current = 1;
        } else if (has_current && str_starts_with(line, "P:")) {
            char *vendor = kv_value(line, "Vendor=");
            if (vendor) {
                free(current.vendor_id);
                current.vendor_id = vendor;
            }
            char *product = kv_value(line, "ProdID=");
            if (product) {
                free(current.product_id);
                current.product_id = product;
            }
        } else if (has_current && str_starts_with(line, "S:")) {
            char *trimmed = da_trim_dup(line);
            if (str_starts_with(trimmed, "S:")) {
                const char *rest = trimmed + 2;
                while (*rest && da_is_space((unsigned char)*rest)) {
                    rest++;
                }
                if (str_starts_with(rest, "Product=")) {
                    free(current.product_name);
                    current.product_name = da_trim_dup(rest + 8);
                }
            }
            free(trimmed);
        }
        free(line);
    }
    if (has_current) {
        da_snapshot_push_binding(snap, current);
    }
    return 0;
}

int da_parse_lspci_ids(const char *text, char **vendor, char **product) {
    *vendor = NULL;
    *product = NULL;
    const char *p = text;
    while ((p = strchr(p, '[')) != NULL) {
        const char *after = p + 1;
        const char *end = strchr(after, ']');
        if (!end) {
            break;
        }
        const char *colon = memchr(after, ':', (size_t)(end - after));
        if (colon && range_is_hex(after, (size_t)(colon - after)) &&
            range_is_hex(colon + 1, (size_t)(end - colon - 1))) {
            free(*vendor);
            free(*product);
            *vendor = trim_range_dup(after, (size_t)(colon - after));
            *product = trim_range_dup(colon + 1, (size_t)(end - colon - 1));
        }
        p = end + 1;
    }
    return 0;
}

int da_parse_lspci(const char *text, da_snapshot *snap) {
    const char *cursor = text;
    char *line = NULL;
    da_driver_binding current;
    memset(&current, 0, sizeof current);
    int has_current = 0;
    while ((line = da_lines_next(&cursor)) != NULL) {
        int indented = line[0] && da_is_space((unsigned char)line[0]);
        if (indented) {
            if (has_current) {
                char *trimmed = da_trim_dup(line);
                const char *prefix = "Kernel driver in use:";
                if (str_starts_with(trimmed, prefix)) {
                    char *driver = da_trim_dup(trimmed + strlen(prefix));
                    if (*driver) {
                        free(current.driver);
                        current.driver = driver;
                    } else {
                        free(driver);
                    }
                }
                free(trimmed);
            }
            free(line);
            continue;
        }
        if (has_current) {
            da_snapshot_push_binding(snap, current);
            memset(&current, 0, sizeof current);
            has_current = 0;
        }
        char *space = strchr(line, ' ');
        if (!space) {
            free(line);
            continue;
        }
        const char *rest = space + 1;
        const char *class_end = strstr(rest, " [");
        size_t class_len = class_end ? (size_t)(class_end - rest) : strlen(rest);
        const char *colon = memchr(rest, ':', class_len);
        if (colon) {
            class_len = (size_t)(colon - rest);
        }
        char *class_name = trim_range_dup(rest, class_len);

        const char *sep = strstr(rest, "]: ");
        char *description =
            sep ? da_trim_dup(sep + 3) : da_trim_dup(rest);
        const char *last = NULL;
        const char *scan = description;
        const char *found = NULL;
        while ((found = strstr(scan, " [")) != NULL) {
            last = found;
            scan = found + 1;
        }
        if (last) {
            char *before = da_xstrndup(description, (size_t)(last - description));
            char *trimmed = da_trim_dup(before);
            free(before);
            free(description);
            description = trimmed;
        }

        char *vendor = NULL;
        char *product = NULL;
        da_parse_lspci_ids(rest, &vendor, &product);

        current.object = da_xstrndup(line, (size_t)(space - line));
        current.bus = da_xstrdup("pci");
        current.class_name = class_name;
        current.driver = da_xstrdup("unknown");
        current.vendor_id = vendor;
        current.product_id = product;
        current.product_name = *description ? description : NULL;
        if (!*description) {
            free(description);
        }
        has_current = 1;
        free(line);
    }
    if (has_current) {
        da_snapshot_push_binding(snap, current);
    }
    return 0;
}

int da_parse_dmesg(const char *text, da_snapshot *snap) {
    const char *cursor = text;
    char *line = NULL;
    while ((line = da_lines_next(&cursor)) != NULL) {
        char *trimmed = da_trim_dup(line);
        char *timestamp = NULL;
        char *message = NULL;
        if (trimmed[0] == '[') {
            char *close = strchr(trimmed + 1, ']');
            if (!close) {
                free(trimmed);
                free(line);
                continue;
            }
            timestamp = da_xstrndup(trimmed + 1,
                                    (size_t)(close - (trimmed + 1)));
            message = da_trim_dup(close + 1);
        } else {
            timestamp = da_xstrdup("");
            message = da_trim_dup(trimmed);
        }
        if (*message) {
            da_log_record record;
            memset(&record, 0, sizeof record);
            record.timestamp = timestamp;
            record.process = da_xstrdup("kernel");
            record.subsystem = da_xstrdup("kernel");
            record.category = da_xstrdup("dmesg");
            record.message = message;
            da_snapshot_push_log(snap, record);
        } else {
            free(timestamp);
            free(message);
        }
        free(trimmed);
        free(line);
    }
    return 0;
}

static da_graph_node *graph_find_node(da_graph *g, const char *id) {
    for (size_t i = 0; i < g->nodes_len; i++) {
        if (strcmp(g->nodes[i].id, id) == 0) {
            return &g->nodes[i];
        }
    }
    return NULL;
}

static const da_graph_node *graph_find_node_const(const da_graph *g,
                                                  const char *id) {
    for (size_t i = 0; i < g->nodes_len; i++) {
        if (strcmp(g->nodes[i].id, id) == 0) {
            return &g->nodes[i];
        }
    }
    return NULL;
}

static void graph_add_node(da_graph *g, const char *id, da_node_kind kind,
                           const char *label, const char *const *keys,
                           const char *const *values, size_t attr_len) {
    if (graph_find_node(g, id)) {
        return;
    }
    da_graph_node node;
    memset(&node, 0, sizeof node);
    node.id = da_xstrdup(id);
    node.kind = kind;
    node.label = da_xstrdup(label ? label : "");
    node.attr_len = attr_len;
    if (attr_len) {
        node.attr_keys = da_xcalloc(attr_len, sizeof *node.attr_keys);
        node.attr_values = da_xcalloc(attr_len, sizeof *node.attr_values);
        for (size_t i = 0; i < attr_len; i++) {
            node.attr_keys[i] = da_xstrdup(keys[i]);
            node.attr_values[i] = da_xstrdup(values[i] ? values[i] : "");
        }
    }
    DA_VEC_PUSH(g->nodes, g->nodes_len, g->nodes_cap, da_graph_node, node);
}

static void graph_add_node_empty(da_graph *g, const char *id, da_node_kind kind,
                                 const char *label) {
    graph_add_node(g, id, kind, label, NULL, NULL, 0);
}

static void graph_push_edge(da_graph *g, const char *from, const char *to,
                            da_edge_kind kind) {
    for (size_t i = 0; i < g->edges_len; i++) {
        da_graph_edge *e = &g->edges[i];
        if (e->kind == kind && strcmp(e->from, from) == 0 &&
            strcmp(e->to, to) == 0) {
            return;
        }
    }
    da_graph_edge edge;
    edge.from = da_xstrdup(from);
    edge.to = da_xstrdup(to);
    edge.kind = kind;
    DA_VEC_PUSH(g->edges, g->edges_len, g->edges_cap, da_graph_edge, edge);
}

static int node_id_cmp(const void *a, const void *b) {
    const da_graph_node *na = a;
    const da_graph_node *nb = b;
    return strcmp(na->id, nb->id);
}

int da_build_graph(const da_snapshot *snap, da_graph *out) {
    memset(out, 0, sizeof *out);

    for (size_t i = 0; i < snap->modules_len; i++) {
        const da_module_info *m = &snap->modules[i];
        da_buf idbuf;
        da_buf_init(&idbuf);
        da_buf_printf(&idbuf, "module:%s", m->name);
        char *id = da_buf_detach(&idbuf);
        char refs[32];
        char size[32];
        snprintf(refs, sizeof refs, "%u", m->refs);
        snprintf(size, sizeof size, "%llu", (unsigned long long)m->size);
        const char *keys[] = {"refs", "size"};
        const char *values[] = {refs, size};
        graph_add_node(out, id, DA_NODE_MODULE, m->name, keys, values,
                       DA_ARRAY_LEN(keys));
        free(id);
    }
    for (size_t i = 0; i < snap->modules_len; i++) {
        const da_module_info *m = &snap->modules[i];
        da_buf idbuf;
        da_buf_init(&idbuf);
        da_buf_printf(&idbuf, "module:%s", m->name);
        char *id = da_buf_detach(&idbuf);
        for (size_t j = 0; j < m->used_by_len; j++) {
            const char *user = m->used_by[j];
            da_buf userbuf;
            da_buf_init(&userbuf);
            da_buf_printf(&userbuf, "module:%s", user);
            char *user_id = da_buf_detach(&userbuf);
            graph_add_node_empty(out, user_id, DA_NODE_MODULE, user);
            graph_push_edge(out, user_id, id, DA_EDGE_DEPENDS_ON);
            free(user_id);
        }
        free(id);
    }

    for (size_t i = 0; i < snap->bindings_len; i++) {
        const da_driver_binding *b = &snap->bindings[i];
        int pci = b->bus && strcmp(b->bus, "pci") == 0;
        const char *prefix = pci ? "pci" : "usb";
        da_buf idbuf;
        da_buf_init(&idbuf);
        da_buf_printf(&idbuf, "%s:%s", prefix, b->object ? b->object : "");
        char *id = da_buf_detach(&idbuf);
        const char *keys[4];
        const char *values[4];
        size_t attr_len = 0;
        keys[attr_len] = "class";
        values[attr_len++] = b->class_name ? b->class_name : "";
        if (b->product_id) {
            keys[attr_len] = "product_id";
            values[attr_len++] = b->product_id;
        }
        if (b->product_name) {
            keys[attr_len] = "product_name";
            values[attr_len++] = b->product_name;
        }
        if (b->vendor_id) {
            keys[attr_len] = "vendor_id";
            values[attr_len++] = b->vendor_id;
        }
        graph_add_node(out, id, pci ? DA_NODE_PCI_DEVICE : DA_NODE_USB_DEVICE,
                       b->object ? b->object : "", keys, values, attr_len);
        const char *driver = b->driver ? b->driver : "";
        if (*driver && strcmp(driver, "unknown") != 0 &&
            strcmp(driver, "not reported") != 0) {
            da_buf drvbuf;
            da_buf_init(&drvbuf);
            da_buf_printf(&drvbuf, "driver:%s", driver);
            char *driver_id = da_buf_detach(&drvbuf);
            graph_add_node_empty(out, driver_id, DA_NODE_DRIVER, driver);
            graph_push_edge(out, id, driver_id, DA_EDGE_BINDS);
            free(driver_id);
        }
        free(id);
    }

    int kernel_added = 0;
    for (size_t i = 0; i < snap->logs_len; i++) {
        const da_log_record *r = &snap->logs[i];
        if (!da_is_error_message(r->message)) {
            continue;
        }
        const char *target =
            (r->subsystem && *r->subsystem) ? r->subsystem : r->process;
        if (!target) {
            target = "";
        }
        if (!kernel_added) {
            graph_add_node_empty(out, "kernel", DA_NODE_KERNEL, "kernel");
            kernel_added = 1;
        }
        da_buf idbuf;
        da_buf_init(&idbuf);
        da_buf_printf(&idbuf, "subsystem:%s", target);
        char *target_id = da_buf_detach(&idbuf);
        graph_add_node_empty(out, target_id, DA_NODE_SUBSYSTEM, target);
        graph_push_edge(out, "kernel", target_id, DA_EDGE_MENTIONS);
        free(target_id);
    }

    qsort(out->nodes, out->nodes_len, sizeof *out->nodes, node_id_cmp);
    return 0;
}

typedef struct cycle_ids {
    char **ids;
    size_t len;
} cycle_ids;

typedef struct cycle_list {
    cycle_ids *items;
    size_t len;
    size_t cap;
} cycle_list;

typedef struct adjacency {
    size_t *to;
    size_t len;
    size_t cap;
} adjacency;

static size_t graph_node_index(const da_graph *g, const char *id) {
    for (size_t i = 0; i < g->nodes_len; i++) {
        if (strcmp(g->nodes[i].id, id) == 0) {
            return i;
        }
    }
    return SIZE_MAX;
}

static int cycle_id_cmp(const void *a, const void *b) {
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static int cycle_cmp(const void *a, const void *b) {
    const cycle_ids *ca = a;
    const cycle_ids *cb = b;
    size_t n = DA_MIN(ca->len, cb->len);
    for (size_t i = 0; i < n; i++) {
        int cmp = strcmp(ca->ids[i], cb->ids[i]);
        if (cmp != 0) {
            return cmp;
        }
    }
    if (ca->len < cb->len) {
        return -1;
    }
    if (ca->len > cb->len) {
        return 1;
    }
    return 0;
}

static void cycle_list_add(cycle_list *list, char **ids, size_t len) {
    for (size_t i = 0; i < list->len; i++) {
        cycle_ids *existing = &list->items[i];
        if (existing->len != len) {
            continue;
        }
        int same = 1;
        for (size_t j = 0; j < len; j++) {
            if (strcmp(existing->ids[j], ids[j]) != 0) {
                same = 0;
                break;
            }
        }
        if (same) {
            for (size_t j = 0; j < len; j++) {
                free(ids[j]);
            }
            free(ids);
            return;
        }
    }
    cycle_ids item;
    item.ids = ids;
    item.len = len;
    DA_VEC_PUSH(list->items, list->len, list->cap, cycle_ids, item);
}

static void cycle_dfs(size_t node, adjacency *adj, unsigned char *state,
                      size_t *stack, size_t *stack_len, const da_graph *graph,
                      cycle_list *cycles) {
    state[node] = 1;
    stack[(*stack_len)++] = node;
    for (size_t i = 0; i < adj[node].len; i++) {
        size_t next = adj[node].to[i];
        if (state[next] == 0) {
            cycle_dfs(next, adj, state, stack, stack_len, graph, cycles);
        } else if (state[next] == 1) {
            size_t pos = SIZE_MAX;
            for (size_t j = 0; j < *stack_len; j++) {
                if (stack[j] == next) {
                    pos = j;
                    break;
                }
            }
            if (pos != SIZE_MAX) {
                size_t len = *stack_len - pos;
                char **ids = da_xcalloc(len, sizeof *ids);
                for (size_t j = 0; j < len; j++) {
                    ids[j] = da_xstrdup(graph->nodes[stack[pos + j]].id);
                }
                qsort(ids, len, sizeof *ids, cycle_id_cmp);
                cycle_list_add(cycles, ids, len);
            }
        }
    }
    (*stack_len)--;
    state[node] = 2;
}

int da_graph_findings(const da_graph *graph, da_finding **out, size_t *len) {
    *out = NULL;
    *len = 0;
    size_t n = graph->nodes_len;
    adjacency *adj = da_xcalloc(n ? n : 1, sizeof *adj);
    for (size_t i = 0; i < graph->edges_len; i++) {
        const da_graph_edge *e = &graph->edges[i];
        if (e->kind != DA_EDGE_DEPENDS_ON) {
            continue;
        }
        size_t from = graph_node_index(graph, e->from);
        size_t to = graph_node_index(graph, e->to);
        if (from == SIZE_MAX || to == SIZE_MAX) {
            continue;
        }
        DA_VEC_PUSH(adj[from].to, adj[from].len, adj[from].cap, size_t, to);
    }

    unsigned char *state = da_xcalloc(n ? n : 1, sizeof *state);
    size_t *stack = da_xcalloc(n ? n : 1, sizeof *stack);
    size_t stack_len = 0;
    cycle_list cycles;
    memset(&cycles, 0, sizeof cycles);
    for (size_t i = 0; i < n; i++) {
        if (adj[i].len > 0 && state[i] == 0) {
            cycle_dfs(i, adj, state, stack, &stack_len, graph, &cycles);
        }
    }

    qsort(cycles.items, cycles.len, sizeof *cycles.items, cycle_cmp);
    da_finding *findings = NULL;
    size_t findings_len = 0;
    size_t findings_cap = 0;
    for (size_t i = 0; i < cycles.len; i++) {
        cycle_ids *cycle = &cycles.items[i];
        char **names = da_xcalloc(cycle->len, sizeof *names);
        for (size_t j = 0; j < cycle->len; j++) {
            const da_graph_node *node =
                graph_find_node_const(graph, cycle->ids[j]);
            names[j] = da_xstrdup(node ? node->label : cycle->ids[j]);
        }
        qsort(names, cycle->len, sizeof *names, cycle_id_cmp);
        da_buf target;
        da_buf message;
        da_buf_init(&target);
        da_buf_init(&message);
        da_buf_puts(&message, "kernel module dependency cycle: ");
        for (size_t j = 0; j < cycle->len; j++) {
            if (j) {
                da_buf_putc(&target, ',');
                da_buf_puts(&message, " -> ");
            }
            da_buf_puts(&target, names[j]);
            da_buf_puts(&message, names[j]);
        }
        da_finding finding;
        finding.severity = DA_SEV_ERROR;
        finding.code = da_xstrdup("module_cycle");
        finding.target = da_buf_detach(&target);
        finding.message = da_buf_detach(&message);
        DA_VEC_PUSH(findings, findings_len, findings_cap, da_finding, finding);
        for (size_t j = 0; j < cycle->len; j++) {
            free(names[j]);
        }
        free(names);
    }

    for (size_t i = 0; i < cycles.len; i++) {
        for (size_t j = 0; j < cycles.items[i].len; j++) {
            free(cycles.items[i].ids[j]);
        }
        free(cycles.items[i].ids);
    }
    free(cycles.items);
    for (size_t i = 0; i < n; i++) {
        free(adj[i].to);
    }
    free(adj);
    free(state);
    free(stack);
    *out = findings;
    *len = findings_len;
    return 0;
}

static da_value *source_status_value(const da_source_status *s) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "name", s->name);
    da_v_obj_set_str(v, "command", s->command);
    da_v_obj_set_bool(v, "ok", s->ok);
    da_v_obj_set_uint(v, "records", s->records);
    if (s->error) {
        da_v_obj_set_str(v, "error", s->error);
    }
    return v;
}

static da_value *module_value(const da_module_info *m) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "name", m->name);
    da_v_obj_set_uint(v, "size", m->size);
    da_v_obj_set_uint(v, "refs", m->refs);
    da_value *used = da_v_array();
    for (size_t i = 0; i < m->used_by_len; i++) {
        da_v_arr_push(used, da_v_str(m->used_by[i]));
    }
    da_v_obj_set(v, "used_by", used);
    return v;
}

static da_value *binding_value(const da_driver_binding *b) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "object", b->object ? b->object : "");
    da_v_obj_set_str(v, "bus", b->bus ? b->bus : "");
    da_v_obj_set_str(v, "class", b->class_name ? b->class_name : "");
    da_v_obj_set_str(v, "driver", b->driver ? b->driver : "");
    if (b->vendor_id) {
        da_v_obj_set_str(v, "vendor_id", b->vendor_id);
    }
    if (b->product_id) {
        da_v_obj_set_str(v, "product_id", b->product_id);
    }
    if (b->product_name) {
        da_v_obj_set_str(v, "product_name", b->product_name);
    }
    return v;
}

static da_value *log_record_value(const da_log_record *r) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "timestamp", r->timestamp ? r->timestamp : "");
    da_v_obj_set_str(v, "process", r->process ? r->process : "");
    da_v_obj_set_str(v, "subsystem", r->subsystem ? r->subsystem : "");
    da_v_obj_set_str(v, "category", r->category ? r->category : "");
    da_v_obj_set_str(v, "message", r->message ? r->message : "");
    return v;
}

static da_value *finding_value(const da_finding *f) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "severity", da_severity_name(f->severity));
    da_v_obj_set_str(v, "code", f->code ? f->code : "");
    da_v_obj_set_str(v, "target", f->target ? f->target : "");
    da_v_obj_set_str(v, "message", f->message ? f->message : "");
    return v;
}

static da_value *graph_node_value(const da_graph_node *n) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "id", n->id);
    da_v_obj_set_str(v, "kind", node_kind_name(n->kind));
    da_v_obj_set_str(v, "label", n->label);
    if (n->attr_len > 0) {
        da_value *attrs = da_v_object();
        for (size_t i = 0; i < n->attr_len; i++) {
            da_v_obj_set_str(attrs, n->attr_keys[i], n->attr_values[i]);
        }
        da_v_obj_set(v, "attrs", attrs);
    }
    return v;
}

static da_value *graph_edge_value(const da_graph_edge *e) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "from", e->from);
    da_v_obj_set_str(v, "to", e->to);
    da_v_obj_set_str(v, "kind", edge_kind_name(e->kind));
    return v;
}

da_value *da_snapshot_to_value(const da_snapshot *snap) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "host", snap->host ? snap->host : "");
    da_v_obj_set_str(v, "platform", da_platform_name(snap->platform));
    da_v_obj_set_uint(v, "collected_at", snap->collected_at);
    da_v_obj_set_str(v, "window", snap->window ? snap->window : "");

    da_value *sources = da_v_array();
    for (size_t i = 0; i < snap->sources_len; i++) {
        da_v_arr_push(sources, source_status_value(&snap->sources[i]));
    }
    da_v_obj_set(v, "sources", sources);

    da_value *modules = da_v_array();
    for (size_t i = 0; i < snap->modules_len; i++) {
        da_v_arr_push(modules, module_value(&snap->modules[i]));
    }
    da_v_obj_set(v, "modules", modules);

    da_value *bindings = da_v_array();
    for (size_t i = 0; i < snap->bindings_len; i++) {
        da_v_arr_push(bindings, binding_value(&snap->bindings[i]));
    }
    da_v_obj_set(v, "bindings", bindings);

    da_value *logs = da_v_array();
    for (size_t i = 0; i < snap->logs_len; i++) {
        da_v_arr_push(logs, log_record_value(&snap->logs[i]));
    }
    da_v_obj_set(v, "logs", logs);

    da_value *findings = da_v_array();
    for (size_t i = 0; i < snap->findings_len; i++) {
        da_v_arr_push(findings, finding_value(&snap->findings[i]));
    }
    da_v_obj_set(v, "findings", findings);

    da_value *graph = da_v_object();
    da_value *nodes = da_v_array();
    for (size_t i = 0; i < snap->graph.nodes_len; i++) {
        da_v_arr_push(nodes, graph_node_value(&snap->graph.nodes[i]));
    }
    da_v_obj_set(graph, "nodes", nodes);
    da_value *edges = da_v_array();
    for (size_t i = 0; i < snap->graph.edges_len; i++) {
        da_v_arr_push(edges, graph_edge_value(&snap->graph.edges[i]));
    }
    da_v_obj_set(graph, "edges", edges);
    da_v_obj_set(v, "graph", graph);
    return v;
}

da_value *da_modules_payload(const da_snapshot *snap) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "host", snap->host ? snap->host : "");
    da_v_obj_set_uint(v, "count", snap->modules_len);
    da_value *modules = da_v_array();
    for (size_t i = 0; i < snap->modules_len; i++) {
        da_v_arr_push(modules, module_value(&snap->modules[i]));
    }
    da_v_obj_set(v, "modules", modules);
    return v;
}

da_value *da_pci_payload(const da_snapshot *snap) {
    size_t count = 0;
    for (size_t i = 0; i < snap->bindings_len; i++) {
        if (snap->bindings[i].bus && strcmp(snap->bindings[i].bus, "pci") == 0) {
            count++;
        }
    }
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "host", snap->host ? snap->host : "");
    da_v_obj_set_uint(v, "count", count);
    da_value *bindings = da_v_array();
    for (size_t i = 0; i < snap->bindings_len; i++) {
        if (snap->bindings[i].bus && strcmp(snap->bindings[i].bus, "pci") == 0) {
            da_v_arr_push(bindings, binding_value(&snap->bindings[i]));
        }
    }
    da_v_obj_set(v, "bindings", bindings);
    return v;
}

da_value *da_bindings_payload(const da_snapshot *snap) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "host", snap->host ? snap->host : "");
    da_v_obj_set_uint(v, "count", snap->bindings_len);
    da_value *bindings = da_v_array();
    for (size_t i = 0; i < snap->bindings_len; i++) {
        da_v_arr_push(bindings, binding_value(&snap->bindings[i]));
    }
    da_v_obj_set(v, "bindings", bindings);
    return v;
}

da_value *da_logs_payload(const da_snapshot *snap) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "host", snap->host ? snap->host : "");
    da_v_obj_set_uint(v, "count", snap->logs_len);
    da_value *logs = da_v_array();
    for (size_t i = 0; i < snap->logs_len; i++) {
        da_v_arr_push(logs, log_record_value(&snap->logs[i]));
    }
    da_v_obj_set(v, "logs", logs);
    da_value *findings = da_v_array();
    for (size_t i = 0; i < snap->findings_len; i++) {
        da_v_arr_push(findings, finding_value(&snap->findings[i]));
    }
    da_v_obj_set(v, "findings", findings);
    return v;
}

int da_analyzer_linux(da_analyzer *a, const char *window, const char *host,
                      char *err, size_t errsz) {
    memset(a, 0, sizeof *a);
    if (da_validate_window(window, err, errsz) != 0) {
        return -1;
    }
    a->backend = DA_BACKEND_LINUX;
    a->platform = DA_PLATFORM_LINUX;
    a->host = da_xstrdup(host ? host : "localhost");
    a->window = da_xstrdup(window);
    return 0;
}

int da_analyzer_native(da_analyzer *a, const char *window, const char *host,
                       const char *replay, const char *dump, char *err,
                       size_t errsz) {
    memset(a, 0, sizeof *a);
    if (da_validate_window(window, err, errsz) != 0) {
        return -1;
    }
    a->backend = DA_BACKEND_NATIVE;
    a->platform = DA_PLATFORM_LINUX;
    a->host = da_xstrdup(host ? host : "localhost");
    a->window = da_xstrdup(window);
    a->replay = replay ? da_xstrdup(replay) : NULL;
    a->dump = dump ? da_xstrdup(dump) : NULL;
    a->flags |= DA_ANALYZER_FLAG_NATIVE;
    if (replay) {
        a->flags |= DA_ANALYZER_FLAG_REPLAY;
    }
    if (dump) {
        a->flags |= DA_ANALYZER_FLAG_DUMP;
    }
    return 0;
}

int da_analyzer_linux_with_native(da_analyzer *a, const char *window,
                                  const char *host, bool native, char *err,
                                  size_t errsz) {
    return native ? da_analyzer_native(a, window, host, NULL, NULL, err, errsz)
                  : da_analyzer_linux(a, window, host, err, errsz);
}

int da_analyzer_container(da_analyzer *a, const char *name, const char *window,
                          char *err, size_t errsz) {
    memset(a, 0, sizeof *a);
    const char *trimmed = name ? name : "";
    while (*trimmed && da_is_space((unsigned char)*trimmed)) {
        trimmed++;
    }
    if (!*trimmed) {
        da_set_error(err, errsz, "analyze: container name is required");
        return -1;
    }
    if (da_validate_window(window, err, errsz) != 0) {
        return -1;
    }
    a->backend = DA_BACKEND_CONTAINER;
    a->platform = DA_PLATFORM_CONTAINER;
    a->host = da_xstrdup(name);
    a->window = da_xstrdup(window);
    a->container = da_xstrdup(name);
    return 0;
}

int da_analyzer_mock(da_analyzer *a, const char *host, da_platform platform) {
    memset(a, 0, sizeof *a);
    a->backend = DA_BACKEND_MOCK;
    a->platform = platform;
    a->host = da_xstrdup(host ? host : "mock-host");
    a->window = da_xstrdup("1h");
    a->flags |= DA_ANALYZER_FLAG_MOCK;
    if (platform == DA_PLATFORM_CONTAINER) {
        a->container = da_xstrdup("mock-container");
    }
    return 0;
}

int da_analyzer_files(da_analyzer *a, const char *dir, const char *host,
                      da_platform platform) {
    memset(a, 0, sizeof *a);
    a->backend = DA_BACKEND_FILES;
    a->platform = platform;
    a->host = da_xstrdup(host ? host : "bundle");
    a->window = da_xstrdup("1h");
    a->dir = da_xstrdup(dir ? dir : "");
    if (platform == DA_PLATFORM_CONTAINER) {
        a->container = da_xstrdup("bundle");
    }
    return 0;
}

const char *da_analyzer_host(const da_analyzer *a) {
    return a->host ? a->host : "";
}

void da_analyzer_free(da_analyzer *a) {
    if (!a) {
        return;
    }
    free(a->host);
    free(a->window);
    free(a->container);
    free(a->dir);
    free(a->replay);
    free(a->dump);
    da_native_cache_free(a);
    memset(a, 0, sizeof *a);
}

static int run_capture(char *const argv[], const char *label, char **out,
                       char *err, size_t errsz) {
    char raw[512];
    raw[0] = '\0';
    if (da_run_command(argv, out, raw, sizeof raw) != 0) {
        da_set_error(err, errsz, "analyze: %s", raw);
        DA_UNUSED(label);
        return -1;
    }
    return 0;
}

static int collect_linux_source(const da_analyzer *a, da_source_key key,
                                da_snapshot *snap, char *err,
                                size_t errsz) {
    char *text = NULL;
    if (key == DA_KEY_MODULES) {
        char *argv[] = {"lsmod", NULL};
        if (run_capture(argv, "lsmod", &text, err, errsz) != 0) {
            return -1;
        }
        da_parse_modules(text, snap);
    } else if (key == DA_KEY_USB) {
        char *argv[] = {"lsusb", NULL};
        if (run_capture(argv, "lsusb", &text, err, errsz) != 0) {
            return -1;
        }
        da_parse_lsusb(text, snap);
    } else if (key == DA_KEY_PCI) {
        char *argv[] = {"lspci", "-Dnnk", NULL};
        if (run_capture(argv, "lspci", &text, err, errsz) != 0) {
            return -1;
        }
        da_parse_lspci(text, snap);
    } else {
        char *argv[] = {"dmesg", "-T", NULL};
        if (run_capture(argv, "dmesg", &text, err, errsz) != 0) {
            return -1;
        }
        da_parse_dmesg(text, snap);
    }
    free(text);
    DA_UNUSED(a);
    return 0;
}

static int collect_container_source(const da_analyzer *a, da_source_key key,
                                    da_snapshot *snap, char *err,
                                    size_t errsz) {
    if (key == DA_KEY_PCI) {
        da_set_error(err, errsz,
                     "analyze: pci source is not supported in containers");
        return -1;
    }
    char *argv[8];
    argv[0] = "docker";
    argv[1] = "exec";
    argv[2] = a->container ? a->container : "";
    if (key == DA_KEY_MODULES) {
        argv[3] = "cat";
        argv[4] = "/proc/modules";
        argv[5] = NULL;
    } else if (key == DA_KEY_USB) {
        argv[3] = "cat";
        argv[4] = "/proc/bus/usb/devices";
        argv[5] = NULL;
    } else {
        argv[3] = "dmesg";
        argv[4] = "-T";
        argv[5] = NULL;
    }
    char *text = NULL;
    if (run_capture(argv, "docker", &text, err, errsz) != 0) {
        return -1;
    }
    if (key == DA_KEY_MODULES) {
        da_parse_modules(text, snap);
    } else if (key == DA_KEY_USB) {
        da_parse_usb_devices_proc(text, snap);
    } else {
        da_parse_dmesg(text, snap);
    }
    free(text);
    return 0;
}

static int collect_mock_source(da_source_key key, da_snapshot *snap) {
    if (key == DA_KEY_MODULES) {
        da_parse_modules(LSMOD_MOCK, snap);
    } else if (key == DA_KEY_USB) {
        da_parse_lsusb(LSUSB_MOCK, snap);
    } else if (key == DA_KEY_PCI) {
        da_parse_lspci(LSPCI_MOCK, snap);
    } else {
        da_parse_dmesg(DMESG_MOCK, snap);
    }
    return 0;
}

static int text_has_proc_usb(const char *text) {
    const char *cursor = text;
    char *line = NULL;
    int found = 0;
    while ((line = da_lines_next(&cursor)) != NULL) {
        if (str_starts_with(line, "T:")) {
            found = 1;
            free(line);
            break;
        }
        free(line);
    }
    return found;
}

static int collect_file_source(const da_analyzer *a, da_source_key key,
                               da_snapshot *snap, char *err, size_t errsz) {
    const char *file = key == DA_KEY_MODULES   ? "modules.txt"
                       : key == DA_KEY_USB     ? "lsusb.txt"
                       : key == DA_KEY_PCI     ? "lspci.txt"
                                               : "dmesg.txt";
    char *path = da_path_join(a->dir ? a->dir : "", file);
    char *text = NULL;
    char raw[512];
    raw[0] = '\0';
    if (da_read_text_file(path, &text, raw, sizeof raw) != 0) {
        da_set_error(err, errsz, "analyze: %s: %s", path, raw);
        free(path);
        return -1;
    }
    if (key == DA_KEY_MODULES) {
        da_parse_modules(text, snap);
    } else if (key == DA_KEY_USB) {
        if (text_has_proc_usb(text)) {
            da_parse_usb_devices_proc(text, snap);
        } else {
            da_parse_lsusb(text, snap);
        }
    } else if (key == DA_KEY_PCI) {
        da_parse_lspci(text, snap);
    } else {
        da_parse_dmesg(text, snap);
    }
    free(text);
    free(path);
    return 0;
}

static int collect_source(da_analyzer *a, da_source_key key, da_snapshot *snap,
                          char *err, size_t errsz) {
    switch (a->backend) {
    case DA_BACKEND_LINUX:
        return collect_linux_source(a, key, snap, err, errsz);
    case DA_BACKEND_CONTAINER:
        return collect_container_source(a, key, snap, err, errsz);
    case DA_BACKEND_MOCK:
        return collect_mock_source(key, snap);
    case DA_BACKEND_FILES:
        return collect_file_source(a, key, snap, err, errsz);
    case DA_BACKEND_NATIVE:
        return da_native_collect_source(a, key, snap, err, errsz);
    }
    da_set_error(err, errsz, "analyze: unknown source backend");
    return -1;
}

static void append_record_findings(da_snapshot *snap) {
    for (size_t i = 0; i < snap->sources_len; i++) {
        da_source_status *source = &snap->sources[i];
        if (source->ok) {
            continue;
        }
        da_finding finding;
        finding.severity = DA_SEV_WARNING;
        finding.code = da_xstrdup("source_unavailable");
        finding.target = da_xstrdup(source->name ? source->name : "");
        finding.message =
            da_xstrdup(source->error ? source->error : "source failed");
        da_snapshot_push_finding(snap, finding);
    }
    for (size_t i = 0; i < snap->logs_len; i++) {
        da_log_record *record = &snap->logs[i];
        if (!da_is_error_message(record->message)) {
            continue;
        }
        const char *target = (record->subsystem && *record->subsystem)
                                 ? record->subsystem
                                 : record->process;
        da_finding finding;
        finding.severity = DA_SEV_ERROR;
        finding.code = da_xstrdup("driver_log_error");
        finding.target = da_xstrdup(target ? target : "");
        finding.message = da_xstrdup(record->message);
        da_snapshot_push_finding(snap, finding);
    }
    for (size_t i = 0; i < snap->bindings_len; i++) {
        da_driver_binding *binding = &snap->bindings[i];
        if (!binding->driver || strcmp(binding->driver, "unknown") != 0) {
            continue;
        }
        da_buf message;
        da_buf_init(&message);
        da_buf_printf(&message, "no driver class reported for %s",
                      binding->object ? binding->object : "");
        da_finding finding;
        finding.severity = DA_SEV_WARNING;
        finding.code = da_xstrdup("driver_unbound");
        finding.target = da_xstrdup(binding->object ? binding->object : "");
        finding.message = da_buf_detach(&message);
        da_snapshot_push_finding(snap, finding);
    }
}

int da_analyzer_snapshot(da_analyzer *a, da_snapshot *out, char *err,
                         size_t errsz) {
    memset(out, 0, sizeof *out);
    out->host = da_xstrdup(a->host ? a->host : "");
    out->platform = a->platform;
    out->collected_at = (uint64_t)da_now_sec();
    out->window = da_xstrdup(a->window ? a->window : "");

    da_source_mask mask = DA_SOURCE_MASK_FOR(a->platform);
    for (uint32_t bits = mask; bits; bits &= bits - 1u) {
        uint32_t index = DA_CTZ(bits);
        da_source_key key = (da_source_key)index;
        char *command = source_key_command(key, a->platform, a->container);
        size_t before =
            out->modules_len + out->bindings_len + out->logs_len;
        char local[2048];
        local[0] = '\0';
        int rc = collect_source(a, key, out, local, sizeof local);
        size_t after = out->modules_len + out->bindings_len + out->logs_len;
        da_source_status status;
        memset(&status, 0, sizeof status);
        status.name = da_xstrdup(da_source_key_name(key));
        status.command = command;
        status.ok = rc == 0;
        status.records = rc == 0 ? after - before : 0;
        status.error = rc == 0
                           ? NULL
                           : da_xstrdup(local[0] ? local : "source failed");
        da_snapshot_push_source(out, status);
    }

    da_build_graph(out, &out->graph);
    append_record_findings(out);
    da_finding *graph_findings = NULL;
    size_t graph_len = 0;
    da_graph_findings(&out->graph, &graph_findings, &graph_len);
    for (size_t i = 0; i < graph_len; i++) {
        da_snapshot_push_finding(out, graph_findings[i]);
    }
    free(graph_findings);
    DA_UNUSED(err);
    DA_UNUSED(errsz);
    return 0;
}
