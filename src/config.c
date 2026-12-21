#include "da_engine.h"

#include "da_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char DEFAULT_CONFIG[] =
    "schema_version: 2\n"
    "instruments:\n"
    "  analyze:\n"
    "    kind: analyze\n"
    "    platform: linux\n"
    "    window: 1h\n"
    "    host: localhost\n"
    "    native: true\n"
    "  linux:\n"
    "    kind: analyze\n"
    "    platform: linux\n"
    "    window: 1h\n"
    "    host: lab-host\n"
    "  linux_native:\n"
    "    kind: analyze\n"
    "    platform: linux\n"
    "    window: 1h\n"
    "    host: lab-host\n"
    "    native: true\n"
    "  container:\n"
    "    kind: analyze\n"
    "    platform: container\n"
    "    container: lab-runner\n"
    "    window: 1h\n"
    "  bundle:\n"
    "    kind: analyze_files\n"
    "    dir: ./bundle\n"
    "    platform: linux\n"
    "    host: lab-host\n"
    "  mockanalyze:\n"
    "    kind: mock_analyze\n"
    "    host: mock-host\n";

static da_instrument_kind instrument_kind_from_name(const char *name) {
#define DA_INSTRUMENT_KIND_PARSE(name_value, text)                             \
    if (strcmp(name, text) == 0) {                                             \
        return name_value;                                                     \
    }
    DA_INSTRUMENT_KIND_LIST(DA_INSTRUMENT_KIND_PARSE)
#undef DA_INSTRUMENT_KIND_PARSE
    return (da_instrument_kind)-1;
}

static int parse_platform(const da_value *value, const char *context,
                          da_platform *out, char *err, size_t errsz) {
    const char *text = da_v_as_string(value);
    if (!text) {
        da_set_error(err, errsz, "yaml: %s: expected a string", context);
        return -1;
    }
    if (strcmp(text, "linux") == 0) {
        *out = DA_PLATFORM_LINUX;
        return 0;
    }
    if (strcmp(text, "container") == 0) {
        *out = DA_PLATFORM_CONTAINER;
        return 0;
    }
    da_set_error(err, errsz, "yaml: %s: unknown platform '%s'", context, text);
    return -1;
}

static int optional_string(const da_value *object, const char *key,
                           const char *context, char **out, char *err,
                           size_t errsz) {
    da_value *value = da_v_obj_get(object, key);
    if (!value || value->type == DA_V_NULL) {
        *out = NULL;
        return 0;
    }
    const char *text = da_v_as_string(value);
    if (!text) {
        da_set_error(err, errsz, "yaml: %s.%s: expected a string", context,
                     key);
        return -1;
    }
    *out = da_xstrdup(text);
    return 0;
}

static int required_string(const da_value *object, const char *key,
                           const char *context, char **out, char *err,
                           size_t errsz) {
    da_value *value = da_v_obj_get(object, key);
    if (!value) {
        da_set_error(err, errsz, "yaml: %s: missing field `%s`", context, key);
        return -1;
    }
    const char *text = da_v_as_string(value);
    if (!text) {
        da_set_error(err, errsz, "yaml: %s.%s: expected a string", context,
                     key);
        return -1;
    }
    *out = da_xstrdup(text);
    return 0;
}

static void instrument_free_fields(da_instrument_config *inst) {
    free(inst->name);
    free(inst->window);
    free(inst->host);
    free(inst->container);
    free(inst->dir);
    memset(inst, 0, sizeof *inst);
}

static int parse_instrument(const char *name, const da_value *value,
                            da_instrument_config *out, char *err,
                            size_t errsz) {
    memset(out, 0, sizeof *out);
    out->name = da_xstrdup(name);
    out->platform = DA_PLATFORM_LINUX;
    if (!value || value->type != DA_V_OBJECT) {
        da_set_error(err, errsz, "yaml: instruments.%s: expected a mapping",
                     name);
        instrument_free_fields(out);
        return -1;
    }
    da_value *kind_value = da_v_obj_get(value, "kind");
    const char *kind_text = da_v_as_string(kind_value);
    if (!kind_text) {
        da_set_error(err, errsz,
                     "yaml: instruments.%s: missing or invalid field `kind`",
                     name);
        instrument_free_fields(out);
        return -1;
    }
    da_instrument_kind kind = instrument_kind_from_name(kind_text);
    if ((int)kind < 0) {
        da_set_error(err, errsz,
                     "yaml: instruments.%s: unknown kind '%s'", name,
                     kind_text);
        instrument_free_fields(out);
        return -1;
    }
    out->kind = kind;
    char context[256];
    snprintf(context, sizeof context, "instruments.%s", name);

    if (kind == DA_INSTR_ANALYZE) {
        out->window = da_xstrdup("1h");
        da_value *platform = da_v_obj_get(value, "platform");
        if (platform &&
            parse_platform(platform, context, &out->platform, err, errsz) !=
                0) {
            instrument_free_fields(out);
            return -1;
        }
        da_value *window = da_v_obj_get(value, "window");
        if (window) {
            const char *text = da_v_as_string(window);
            if (!text) {
                da_set_error(err, errsz, "yaml: %s.window: expected a string",
                             context);
                instrument_free_fields(out);
                return -1;
            }
            free(out->window);
            out->window = da_xstrdup(text);
        }
        if (optional_string(value, "host", context, &out->host, err, errsz) !=
                0 ||
            optional_string(value, "container", context, &out->container, err,
                            errsz) != 0) {
            instrument_free_fields(out);
            return -1;
        }
        da_value *native = da_v_obj_get(value, "native");
        if (native) {
            int flag = 0;
            if (da_v_as_bool(native, &flag) != 0) {
                da_set_error(err, errsz, "yaml: %s.native: expected a boolean",
                             context);
                instrument_free_fields(out);
                return -1;
            }
            out->native = flag != 0;
        }
    } else if (kind == DA_INSTR_MOCK_ANALYZE) {
        if (optional_string(value, "host", context, &out->host, err, errsz) !=
            0) {
            instrument_free_fields(out);
            return -1;
        }
    } else {
        if (required_string(value, "dir", context, &out->dir, err, errsz) !=
            0) {
            instrument_free_fields(out);
            return -1;
        }
        da_value *platform = da_v_obj_get(value, "platform");
        if (platform &&
            parse_platform(platform, context, &out->platform, err, errsz) !=
                0) {
            instrument_free_fields(out);
            return -1;
        }
        if (optional_string(value, "host", context, &out->host, err, errsz) !=
            0) {
            instrument_free_fields(out);
            return -1;
        }
    }
    return 0;
}

int da_lab_config_parse(const char *text, da_lab_config *cfg, char *err,
                        size_t errsz) {
    memset(cfg, 0, sizeof *cfg);
    cfg->schema_version = 2;
    da_value *root = da_v_parse_yaml(text, err, errsz);
    if (!root) {
        return -1;
    }
    if (root->type != DA_V_OBJECT) {
        da_set_error(err, errsz, "yaml: expected a mapping at the document root");
        da_v_free(root);
        return -1;
    }
    da_value *schema = da_v_obj_get(root, "schema_version");
    if (schema) {
        uint64_t version = 0;
        if (da_v_as_u64(schema, &version) != 0 || version > UINT32_MAX) {
            da_set_error(err, errsz,
                         "yaml: schema_version: expected an unsigned integer");
            da_v_free(root);
            return -1;
        }
        cfg->schema_version = (uint32_t)version;
    }
    da_value *instruments = da_v_obj_get(root, "instruments");
    if (!instruments || instruments->type != DA_V_OBJECT) {
        da_set_error(err, errsz, "yaml: instruments: expected a mapping");
        da_v_free(root);
        return -1;
    }
    for (size_t i = 0; i < da_v_obj_len(instruments); i++) {
        const char *name = da_v_obj_key_at(instruments, i);
        da_instrument_config inst;
        if (parse_instrument(name, da_v_obj_val_at(instruments, i), &inst, err,
                             errsz) != 0) {
            da_lab_config_free(cfg);
            da_v_free(root);
            return -1;
        }
        DA_VEC_PUSH(cfg->instruments, cfg->len, cfg->cap,
                    da_instrument_config, inst);
    }
    da_v_free(root);
    return 0;
}

int da_lab_config_default(da_lab_config *cfg, char *err, size_t errsz) {
    return da_lab_config_parse(DEFAULT_CONFIG, cfg, err, errsz);
}

int da_lab_config_load(const char *path, da_lab_config *cfg, char *err,
                       size_t errsz) {
    char *text = NULL;
    char raw[512];
    raw[0] = '\0';
    if (da_read_text_file(path, &text, raw, sizeof raw) != 0) {
        da_set_error(err, errsz, "io: %s", raw);
        return -1;
    }
    int rc = da_lab_config_parse(text, cfg, err, errsz);
    free(text);
    return rc;
}

void da_lab_config_free(da_lab_config *cfg) {
    if (!cfg) {
        return;
    }
    for (size_t i = 0; i < cfg->len; i++) {
        instrument_free_fields(&cfg->instruments[i]);
    }
    free(cfg->instruments);
    memset(cfg, 0, sizeof *cfg);
}

da_instrument_config *da_lab_config_find(const da_lab_config *cfg,
                                         const char *name) {
    if (!cfg) {
        return NULL;
    }
    for (size_t i = 0; i < cfg->len; i++) {
        if (strcmp(cfg->instruments[i].name, name) == 0) {
            return &cfg->instruments[i];
        }
    }
    return NULL;
}

int da_analyzer_from_config(const da_lab_config *cfg, const char *name,
                            da_analyzer *out, char *err, size_t errsz) {
    da_instrument_config *inst = da_lab_config_find(cfg, name);
    if (!inst) {
        da_set_error(err, errsz, "config: unknown instrument '%s'", name);
        return -1;
    }
    switch (inst->kind) {
    case DA_INSTR_ANALYZE:
        if (inst->platform == DA_PLATFORM_CONTAINER) {
            if (!inst->container) {
                da_set_error(
                    err, errsz,
                    "config: container name is required for platform container");
                return -1;
            }
            return da_analyzer_container(out, inst->container, inst->window, err,
                                         errsz);
        }
        return da_analyzer_linux_with_native(out, inst->window, inst->host,
                                             inst->native, err, errsz);
    case DA_INSTR_MOCK_ANALYZE:
        da_analyzer_mock(out, inst->host ? inst->host : inst->name,
                         DA_PLATFORM_LINUX);
        return 0;
    case DA_INSTR_ANALYZE_FILES:
        da_analyzer_files(out, inst->dir, inst->host ? inst->host : inst->name,
                          inst->platform);
        return 0;
    }
    da_set_error(err, errsz, "config: unknown instrument kind");
    return -1;
}
