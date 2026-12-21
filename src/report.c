#include "da_engine.h"

#include "da_util.h"
#include "engine_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static da_value *log_event_value(const da_log_event *e) {
    da_value *v = da_v_object();
    da_v_obj_set_uint(v, "ts", e->ts);
    da_v_obj_set_str(v, "level", e->level ? e->level : "");
    da_v_obj_set_str(v, "target", e->target ? e->target : "");
    da_v_obj_set_str(v, "op", e->op ? e->op : "");
    da_v_obj_set_str(v, "message", e->message ? e->message : "");
    return v;
}

da_value *da_envelope_ok(const char *command, const char *target,
                         da_value *data, const da_log_event_vec *logs) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "schema_version", DA_SCHEMA_VERSION);
    da_v_obj_set_str(v, "command", command ? command : "");
    da_v_obj_set_str(v, "target", target ? target : "");
    da_v_obj_set_str(v, "status", "ok");
    da_v_obj_set_uint(v, "timestamp", (unsigned long long)da_now_sec());
    da_value *log_array = da_v_array();
    if (logs) {
        for (size_t i = 0; i < logs->len; i++) {
            da_v_arr_push(log_array, log_event_value(&logs->items[i]));
        }
    }
    da_v_obj_set(v, "logs", log_array);
    da_v_obj_set(v, "data", data);
    return v;
}

da_value *da_error_envelope(const char *command, const char *error) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "schema_version", DA_SCHEMA_VERSION);
    da_v_obj_set_str(v, "command", command ? command : "");
    da_v_obj_set_str(v, "target", "");
    da_v_obj_set_str(v, "status", "error");
    da_v_obj_set_uint(v, "timestamp", (unsigned long long)da_now_sec());
    da_v_obj_set(v, "logs", da_v_array());
    da_value *data = da_v_object();
    da_v_obj_set_str(data, "error", error ? error : "");
    da_v_obj_set(v, "data", data);
    return v;
}

int da_write_text(const char *path, const char *text, char *err, size_t errsz) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        char os[256];
        da_set_error(err, errsz, "io: %s",
                     da_os_error(errno, os, sizeof os));
        return -1;
    }
    size_t len = strlen(text);
    if (len && fwrite(text, 1, len, f) != len) {
        char os[256];
        int saved = errno ? errno : EIO;
        fclose(f);
        da_set_error(err, errsz, "io: %s",
                     da_os_error(saved, os, sizeof os));
        return -1;
    }
    if (fclose(f) != 0) {
        char os[256];
        int saved = errno ? errno : EIO;
        da_set_error(err, errsz, "io: %s",
                     da_os_error(saved, os, sizeof os));
        return -1;
    }
    return 0;
}

int da_emit_value(const da_value *envelope, da_output_format format,
                  const char *out_path, char *err, size_t errsz) {
    char *text = NULL;
    if (format == DA_OUTPUT_JSON) {
        text = da_v_to_json(envelope, 1);
    } else if (format == DA_OUTPUT_YAML) {
        text = da_v_to_yaml(envelope);
    } else {
        if (da_csv_from_value(envelope, &text, err, errsz) != 0) {
            return -1;
        }
    }
    int rc = 0;
    if (out_path) {
        rc = da_write_text(out_path, text, err, errsz);
    } else {
        size_t len = strlen(text);
        if ((len && fwrite(text, 1, len, stdout) != len) || fputc('\n', stdout) == EOF ||
            fflush(stdout) != 0) {
            da_set_error(err, errsz, "io: stdout: %s", strerror(errno));
            rc = -1;
        }
    }
    free(text);
    return rc;
}

static void csv_append_cell(da_buf *b, const char *text) {
    int quote = strchr(text, ',') != NULL || strchr(text, '"') != NULL ||
                strchr(text, '\n') != NULL;
    if (!quote) {
        da_buf_puts(b, text);
        return;
    }
    da_buf_putc(b, '"');
    for (const char *p = text; *p; p++) {
        if (*p == '"') {
            da_buf_puts(b, "\"\"");
        } else {
            da_buf_putc(b, *p);
        }
    }
    da_buf_putc(b, '"');
}

char *da_findings_csv(const da_finding *findings, size_t len, char *err,
                      size_t errsz) {
    if (len == 0) {
        da_set_error(err, errsz, "report: no findings to export");
        return NULL;
    }
    da_buf b;
    da_buf_init(&b);
    da_buf_puts(&b, "severity,code,target,message\n");
    for (size_t i = 0; i < len; i++) {
        const da_finding *f = &findings[i];
        csv_append_cell(&b, da_severity_name(f->severity));
        da_buf_putc(&b, ',');
        csv_append_cell(&b, f->code ? f->code : "");
        da_buf_putc(&b, ',');
        csv_append_cell(&b, f->target ? f->target : "");
        da_buf_putc(&b, ',');
        csv_append_cell(&b, f->message ? f->message : "");
        da_buf_putc(&b, '\n');
    }
    return da_buf_detach(&b);
}

static da_severity parse_severity_text(const char *text, int *ok) {
#define DA_SEVERITY_PARSE_CASE(name, value)                                    \
    if (strcmp(text, value) == 0) {                                            \
        *ok = 1;                                                               \
        return name;                                                           \
    }
    DA_SEVERITY_LIST(DA_SEVERITY_PARSE_CASE)
#undef DA_SEVERITY_PARSE_CASE
    *ok = 0;
    return DA_SEV_INFO;
}

static int append_findings_array(const da_value *items, da_snapshot *snap,
                                 char *err, size_t errsz) {
    if (!items || items->type != DA_V_ARRAY) {
        return 0;
    }
    for (size_t i = 0; i < da_v_arr_len(items); i++) {
        da_value *item = da_v_arr_get(items, i);
        if (!item || item->type != DA_V_OBJECT) {
            da_set_error(err, errsz, "json: finding is not an object");
            return -1;
        }
        da_value *sev_value = da_v_obj_get(item, "severity");
        const char *sev_text = da_v_as_string(sev_value);
        if (!sev_text) {
            da_set_error(err, errsz, "json: finding missing field `severity`");
            return -1;
        }
        int ok = 0;
        da_severity severity = parse_severity_text(sev_text, &ok);
        if (!ok) {
            da_set_error(err, errsz, "json: unknown severity '%s'", sev_text);
            return -1;
        }
        da_value *code = da_v_obj_get(item, "code");
        da_value *target = da_v_obj_get(item, "target");
        da_value *message = da_v_obj_get(item, "message");
        const char *code_text = da_v_as_string(code);
        const char *target_text = da_v_as_string(target);
        const char *message_text = da_v_as_string(message);
        if (!code_text || !target_text || !message_text) {
            da_set_error(err, errsz,
                         "json: finding missing code, target, or message");
            return -1;
        }
        da_finding finding;
        finding.severity = severity;
        finding.code = da_xstrdup(code_text);
        finding.target = da_xstrdup(target_text);
        finding.message = da_xstrdup(message_text);
        da_snapshot_push_finding(snap, finding);
    }
    return 0;
}

static int collect_step_findings(const da_value *steps, da_snapshot *snap,
                                 char *err, size_t errsz) {
    if (!steps || steps->type != DA_V_ARRAY) {
        return 0;
    }
    for (size_t i = 0; i < da_v_arr_len(steps); i++) {
        const da_value *step = da_v_arr_get(steps, i);
        const da_value *data = da_v_obj_get(step, "data");
        const da_value *findings = da_v_obj_get(data, "findings");
        if (findings && findings->type == DA_V_ARRAY) {
            if (append_findings_array(findings, snap, err, errsz) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int extract_findings(const da_value *value, da_snapshot *snap,
                            char *err, size_t errsz) {
    da_value *top = da_v_obj_get(value, "findings");
    if (top && top->type == DA_V_ARRAY) {
        if (append_findings_array(top, snap, err, errsz) != 0) {
            return -1;
        }
    }
    da_value *data = da_v_obj_get(value, "data");
    if (data) {
        da_value *findings = da_v_obj_get(data, "findings");
        if (findings && findings->type == DA_V_ARRAY) {
            if (append_findings_array(findings, snap, err, errsz) != 0) {
                return -1;
            }
        }
        da_value *steps = da_v_obj_get(data, "steps");
        if (collect_step_findings(steps, snap, err, errsz) != 0) {
            return -1;
        }
    }
    da_value *steps = da_v_obj_get(value, "steps");
    if (collect_step_findings(steps, snap, err, errsz) != 0) {
        return -1;
    }
    return 0;
}

static int cstring_ptr_cmp(const void *a, const void *b) {
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static void csv_append_value(da_buf *b, const da_value *value) {
    if (!value || value->type == DA_V_NULL) {
        return;
    }
    if (value->type == DA_V_STRING) {
        csv_append_cell(b, value->as.string);
        return;
    }
    char *text = da_v_to_json(value, 0);
    csv_append_cell(b, text);
    free(text);
}

static char *records_csv(const da_value *rows, char *err, size_t errsz) {
    if (!rows || rows->type != DA_V_ARRAY || da_v_arr_len(rows) == 0) {
        da_set_error(err, errsz, "report: no record objects to export");
        return NULL;
    }
    const da_value *first = da_v_arr_get(rows, 0);
    if (!first || first->type != DA_V_OBJECT) {
        da_set_error(err, errsz, "report: no record objects to export");
        return NULL;
    }
    size_t header_count = da_v_obj_len(first);
    const char **headers = da_xcalloc(header_count ? header_count : 1,
                                      sizeof *headers);
    for (size_t i = 0; i < header_count; i++) {
        headers[i] = da_v_obj_key_at(first, i);
    }
    qsort(headers, header_count, sizeof *headers, cstring_ptr_cmp);

    da_buf b;
    da_buf_init(&b);
    for (size_t i = 0; i < header_count; i++) {
        if (i) {
            da_buf_putc(&b, ',');
        }
        da_buf_puts(&b, headers[i]);
    }
    da_buf_putc(&b, '\n');

    for (size_t r = 0; r < da_v_arr_len(rows); r++) {
        const da_value *row = da_v_arr_get(rows, r);
        if (!row || row->type != DA_V_OBJECT) {
            free(headers);
            da_buf_free(&b);
            da_set_error(err, errsz, "report: record is not an object");
            return NULL;
        }
        for (size_t c = 0; c < header_count; c++) {
            if (c) {
                da_buf_putc(&b, ',');
            }
            const da_value *cell = da_v_obj_get(row, headers[c]);
            if (cell) {
                csv_append_value(&b, cell);
            }
        }
        da_buf_putc(&b, '\n');
    }
    free(headers);
    return da_buf_detach(&b);
}

int da_csv_from_value(const da_value *value, char **out, char *err,
                      size_t errsz) {
    da_snapshot tmp;
    memset(&tmp, 0, sizeof tmp);
    if (extract_findings(value, &tmp, err, errsz) != 0) {
        da_snapshot_free(&tmp);
        return -1;
    }
    if (tmp.findings_len > 0) {
        char *csv = da_findings_csv(tmp.findings, tmp.findings_len, err, errsz);
        da_snapshot_free(&tmp);
        if (!csv) {
            return -1;
        }
        *out = csv;
        return 0;
    }
    da_snapshot_free(&tmp);

    const da_value *data = da_v_obj_get(value, "data");
    if (!data) {
        data = value;
    }
    static const char *const keys[] = {"modules", "bindings", "logs", "sources",
                                       "steps"};
    for (size_t i = 0; i < DA_ARRAY_LEN(keys); i++) {
        const da_value *rows = da_v_obj_get(data, keys[i]);
        if (rows && rows->type == DA_V_ARRAY && da_v_arr_len(rows) > 0) {
            char *csv = records_csv(rows, err, errsz);
            if (!csv) {
                return -1;
            }
            *out = csv;
            return 0;
        }
    }
    if (data->type == DA_V_ARRAY && da_v_arr_len(data) > 0) {
        char *csv = records_csv(data, err, errsz);
        if (!csv) {
            return -1;
        }
        *out = csv;
        return 0;
    }
    da_set_error(err, errsz, "report: no tabular data found for CSV output");
    return -1;
}

char *da_markdown_from_value(const da_value *value, char *err, size_t errsz) {
    char *pretty = da_v_to_json(value, 1);
    if (!pretty) {
        da_set_error(err, errsz, "json: failed to serialize value");
        return NULL;
    }
    da_buf b;
    da_buf_init(&b);
    da_buf_puts(&b, "# driveranalyzer report\n\nGenerated by "
                    "`driveranalyzer report`.\n\n```json\n");
    da_buf_puts(&b, pretty);
    da_buf_puts(&b, "\n```\n");
    free(pretty);
    return da_buf_detach(&b);
}
