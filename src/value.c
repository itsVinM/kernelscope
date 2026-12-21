#include "da_value.h"

#include "da_util.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

da_value *da_v_null(void) {
    da_value *v = da_xcalloc(1, sizeof *v);
    v->type = DA_V_NULL;
    return v;
}

da_value *da_v_bool(int value) {
    da_value *v = da_v_null();
    v->type = DA_V_BOOL;
    v->as.boolean = value != 0;
    return v;
}

da_value *da_v_int(long long value) {
    da_value *v = da_v_null();
    v->type = DA_V_NUMBER;
    v->as.number.kind = DA_NUM_SIGNED;
    v->as.number.i = value;
    return v;
}

da_value *da_v_uint(unsigned long long value) {
    da_value *v = da_v_null();
    v->type = DA_V_NUMBER;
    v->as.number.kind = DA_NUM_UNSIGNED;
    v->as.number.u = value;
    return v;
}

da_value *da_v_real(double value) {
    da_value *v = da_v_null();
    v->type = DA_V_NUMBER;
    v->as.number.kind = DA_NUM_REAL;
    v->as.number.d = value;
    return v;
}

da_value *da_v_strn(const char *value, size_t len) {
    da_value *v = da_v_null();
    v->type = DA_V_STRING;
    v->as.string = da_xstrndup(value ? value : "", len);
    return v;
}

da_value *da_v_str(const char *value) {
    return da_v_strn(value ? value : "", value ? strlen(value) : 0);
}

da_value *da_v_array(void) {
    da_value *v = da_v_null();
    v->type = DA_V_ARRAY;
    return v;
}

da_value *da_v_object(void) {
    da_value *v = da_v_null();
    v->type = DA_V_OBJECT;
    return v;
}

void da_v_free(da_value *v) {
    if (!v) {
        return;
    }
    switch (v->type) {
    case DA_V_STRING:
        free(v->as.string);
        break;
    case DA_V_ARRAY:
        for (size_t i = 0; i < v->as.array.len; i++) {
            da_v_free(v->as.array.items[i]);
        }
        free(v->as.array.items);
        break;
    case DA_V_OBJECT:
        for (size_t i = 0; i < v->as.object.len; i++) {
            free(v->as.object.pairs[i].key);
            da_v_free(v->as.object.pairs[i].value);
        }
        free(v->as.object.pairs);
        break;
    default:
        break;
    }
    free(v);
}

da_value *da_v_clone(const da_value *v) {
    if (!v) {
        return NULL;
    }
    switch (v->type) {
    case DA_V_NULL:
        return da_v_null();
    case DA_V_BOOL:
        return da_v_bool(v->as.boolean);
    case DA_V_NUMBER:
        switch (v->as.number.kind) {
        case DA_NUM_SIGNED:
            return da_v_int(v->as.number.i);
        case DA_NUM_UNSIGNED:
            return da_v_uint(v->as.number.u);
        case DA_NUM_REAL:
            return da_v_real(v->as.number.d);
        }
        break;
    case DA_V_STRING:
        return da_v_str(v->as.string);
    case DA_V_ARRAY: {
        da_value *out = da_v_array();
        for (size_t i = 0; i < v->as.array.len; i++) {
            da_v_arr_push(out, da_v_clone(v->as.array.items[i]));
        }
        return out;
    }
    case DA_V_OBJECT: {
        da_value *out = da_v_object();
        for (size_t i = 0; i < v->as.object.len; i++) {
            da_v_obj_set(out, v->as.object.pairs[i].key,
                         da_v_clone(v->as.object.pairs[i].value));
        }
        return out;
    }
    }
    return da_v_null();
}

int da_v_obj_set(da_value *object, const char *key, da_value *value) {
    if (!object || object->type != DA_V_OBJECT) {
        da_v_free(value);
        return -1;
    }
    for (size_t i = 0; i < object->as.object.len; i++) {
        if (strcmp(object->as.object.pairs[i].key, key) == 0) {
            da_v_free(object->as.object.pairs[i].value);
            object->as.object.pairs[i].value = value;
            return 0;
        }
    }
    if (object->as.object.len == object->as.object.cap) {
        size_t cap = object->as.object.cap ? object->as.object.cap * 2 : 8;
        object->as.object.pairs = da_xrealloc(
            object->as.object.pairs, cap * sizeof *object->as.object.pairs);
        object->as.object.cap = cap;
    }
    size_t i = object->as.object.len++;
    object->as.object.pairs[i].key = da_xstrdup(key);
    object->as.object.pairs[i].value = value;
    return 0;
}

void da_v_obj_set_str(da_value *object, const char *key, const char *value) {
    da_v_obj_set(object, key, da_v_str(value));
}

void da_v_obj_set_int(da_value *object, const char *key, long long value) {
    da_v_obj_set(object, key, da_v_int(value));
}

void da_v_obj_set_uint(da_value *object, const char *key,
                       unsigned long long value) {
    da_v_obj_set(object, key, da_v_uint(value));
}

void da_v_obj_set_bool(da_value *object, const char *key, int value) {
    da_v_obj_set(object, key, da_v_bool(value));
}

void da_v_obj_set_null(da_value *object, const char *key) {
    da_v_obj_set(object, key, da_v_null());
}

da_value *da_v_obj_get(const da_value *object, const char *key) {
    if (!object || object->type != DA_V_OBJECT) {
        return NULL;
    }
    for (size_t i = 0; i < object->as.object.len; i++) {
        if (strcmp(object->as.object.pairs[i].key, key) == 0) {
            return object->as.object.pairs[i].value;
        }
    }
    return NULL;
}

size_t da_v_obj_len(const da_value *object) {
    return object && object->type == DA_V_OBJECT ? object->as.object.len : 0;
}

const char *da_v_obj_key_at(const da_value *object, size_t index) {
    if (!object || object->type != DA_V_OBJECT ||
        index >= object->as.object.len) {
        return NULL;
    }
    return object->as.object.pairs[index].key;
}

da_value *da_v_obj_val_at(const da_value *object, size_t index) {
    if (!object || object->type != DA_V_OBJECT ||
        index >= object->as.object.len) {
        return NULL;
    }
    return object->as.object.pairs[index].value;
}

int da_v_arr_push(da_value *array, da_value *value) {
    if (!array || array->type != DA_V_ARRAY) {
        da_v_free(value);
        return -1;
    }
    if (array->as.array.len == array->as.array.cap) {
        size_t cap = array->as.array.cap ? array->as.array.cap * 2 : 8;
        array->as.array.items = da_xrealloc(
            array->as.array.items, cap * sizeof *array->as.array.items);
        array->as.array.cap = cap;
    }
    array->as.array.items[array->as.array.len++] = value;
    return 0;
}

size_t da_v_arr_len(const da_value *array) {
    return array && array->type == DA_V_ARRAY ? array->as.array.len : 0;
}

da_value *da_v_arr_get(const da_value *array, size_t index) {
    if (!array || array->type != DA_V_ARRAY || index >= array->as.array.len) {
        return NULL;
    }
    return array->as.array.items[index];
}

const char *da_v_as_string(const da_value *value) {
    return value && value->type == DA_V_STRING ? value->as.string : NULL;
}

int da_v_as_bool(const da_value *value, int *out) {
    if (!value || value->type != DA_V_BOOL) {
        return -1;
    }
    *out = value->as.boolean;
    return 0;
}

int da_v_as_u64(const da_value *value, uint64_t *out) {
    if (!value || value->type != DA_V_NUMBER) {
        return -1;
    }
    switch (value->as.number.kind) {
    case DA_NUM_SIGNED:
        if (value->as.number.i < 0) {
            return -1;
        }
        *out = (uint64_t)value->as.number.i;
        return 0;
    case DA_NUM_UNSIGNED:
        *out = (uint64_t)value->as.number.u;
        return 0;
    case DA_NUM_REAL: {
        double d = value->as.number.d;
        if (d < 0 || d > 18446744073709551615.0 || floor(d) != d) {
            return -1;
        }
        *out = (uint64_t)d;
        return 0;
    }
    }
    return -1;
}

int da_v_as_i64(const da_value *value, int64_t *out) {
    if (!value || value->type != DA_V_NUMBER) {
        return -1;
    }
    switch (value->as.number.kind) {
    case DA_NUM_SIGNED:
        *out = (int64_t)value->as.number.i;
        return 0;
    case DA_NUM_UNSIGNED:
        if (value->as.number.u > (unsigned long long)INT64_MAX) {
            return -1;
        }
        *out = (int64_t)value->as.number.u;
        return 0;
    case DA_NUM_REAL: {
        double d = value->as.number.d;
        if (floor(d) != d || d < (double)INT64_MIN || d > (double)INT64_MAX) {
            return -1;
        }
        *out = (int64_t)d;
        return 0;
    }
    }
    return -1;
}

static void json_string(da_buf *b, const char *text) {
    da_buf_putc(b, '"');
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        switch (*p) {
        case '"':
            da_buf_puts(b, "\\\"");
            break;
        case '\\':
            da_buf_puts(b, "\\\\");
            break;
        case '\b':
            da_buf_puts(b, "\\b");
            break;
        case '\f':
            da_buf_puts(b, "\\f");
            break;
        case '\n':
            da_buf_puts(b, "\\n");
            break;
        case '\r':
            da_buf_puts(b, "\\r");
            break;
        case '\t':
            da_buf_puts(b, "\\t");
            break;
        default:
            if (*p < 0x20) {
                da_buf_printf(b, "\\u%04x", *p);
            } else {
                da_buf_putc(b, (char)*p);
            }
            break;
        }
    }
    da_buf_putc(b, '"');
}

static void json_number(da_buf *b, const da_value *v) {
    switch (v->as.number.kind) {
    case DA_NUM_SIGNED:
        da_buf_printf(b, "%lld", v->as.number.i);
        break;
    case DA_NUM_UNSIGNED:
        da_buf_printf(b, "%llu", v->as.number.u);
        break;
    case DA_NUM_REAL: {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "%.17g", v->as.number.d);
        da_buf_puts(b, tmp);
        break;
    }
    }
}

static void json_indent(da_buf *b, int indent) {
    for (int i = 0; i < indent; i++) {
        da_buf_putc(b, ' ');
    }
}

static void json_write(da_buf *b, const da_value *v, int indent, int pretty) {
    switch (v->type) {
    case DA_V_NULL:
        da_buf_puts(b, "null");
        break;
    case DA_V_BOOL:
        da_buf_puts(b, v->as.boolean ? "true" : "false");
        break;
    case DA_V_NUMBER:
        json_number(b, v);
        break;
    case DA_V_STRING:
        json_string(b, v->as.string);
        break;
    case DA_V_ARRAY:
        if (v->as.array.len == 0) {
            da_buf_puts(b, "[]");
            break;
        }
        da_buf_putc(b, '[');
        if (pretty) {
            da_buf_putc(b, '\n');
        }
        for (size_t i = 0; i < v->as.array.len; i++) {
            if (pretty) {
                json_indent(b, indent + 2);
            }
            json_write(b, v->as.array.items[i], indent + 2, pretty);
            if (i + 1 < v->as.array.len) {
                da_buf_putc(b, ',');
            }
            if (pretty) {
                da_buf_putc(b, '\n');
            }
        }
        if (pretty) {
            json_indent(b, indent);
        }
        da_buf_putc(b, ']');
        break;
    case DA_V_OBJECT:
        if (v->as.object.len == 0) {
            da_buf_puts(b, "{}");
            break;
        }
        da_buf_putc(b, '{');
        if (pretty) {
            da_buf_putc(b, '\n');
        }
        for (size_t i = 0; i < v->as.object.len; i++) {
            if (pretty) {
                json_indent(b, indent + 2);
            }
            json_string(b, v->as.object.pairs[i].key);
            da_buf_putc(b, ':');
            if (pretty) {
                da_buf_putc(b, ' ');
            }
            json_write(b, v->as.object.pairs[i].value, indent + 2, pretty);
            if (i + 1 < v->as.object.len) {
                da_buf_putc(b, ',');
            }
            if (pretty) {
                da_buf_putc(b, '\n');
            }
        }
        if (pretty) {
            json_indent(b, indent);
        }
        da_buf_putc(b, '}');
        break;
    }
}

char *da_v_to_json(const da_value *value, int pretty) {
    da_buf b;
    da_buf_init(&b);
    json_write(&b, value, 0, pretty);
    return da_buf_detach(&b);
}

typedef struct json_parser {
    const char *base;
    const char *p;
    char *err;
    size_t errsz;
    int depth;
} json_parser;

static int json_fail(json_parser *jp, const char *fmt, ...) {
    da_buf b;
    da_buf_init(&b);
    da_buf_printf(&b, "json: ");
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int need = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (need > 0) {
        da_buf_reserve(&b, (size_t)need);
        vsnprintf(b.data + b.len, b.cap - b.len, fmt, ap);
        b.len += (size_t)need;
    }
    va_end(ap);
    da_set_error(jp->err, jp->errsz, "%s", b.data ? b.data : "json: error");
    da_buf_free(&b);
    return -1;
}

static void json_skip_ws(json_parser *jp) {
    while (*jp->p && (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\n' ||
                       *jp->p == '\r')) {
        jp->p++;
    }
}

static int hex_value(int c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static int json_hex4(json_parser *jp, unsigned *out) {
    unsigned value = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_value((unsigned char)jp->p[i]);
        if (h < 0) {
            return json_fail(jp, "invalid unicode escape at byte %zu",
                             (size_t)(jp->p - jp->base));
        }
        value = (value << 4) | (unsigned)h;
    }
    jp->p += 4;
    *out = value;
    return 0;
}

static void utf8_put(da_buf *b, unsigned codepoint) {
    if (codepoint <= 0x7f) {
        da_buf_putc(b, (char)codepoint);
    } else if (codepoint <= 0x7ff) {
        da_buf_putc(b, (char)(0xc0 | (codepoint >> 6)));
        da_buf_putc(b, (char)(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0xffff) {
        da_buf_putc(b, (char)(0xe0 | (codepoint >> 12)));
        da_buf_putc(b, (char)(0x80 | ((codepoint >> 6) & 0x3f)));
        da_buf_putc(b, (char)(0x80 | (codepoint & 0x3f)));
    } else {
        da_buf_putc(b, (char)(0xf0 | (codepoint >> 18)));
        da_buf_putc(b, (char)(0x80 | ((codepoint >> 12) & 0x3f)));
        da_buf_putc(b, (char)(0x80 | ((codepoint >> 6) & 0x3f)));
        da_buf_putc(b, (char)(0x80 | (codepoint & 0x3f)));
    }
}

static int json_parse_string(json_parser *jp, char **out) {
    if (*jp->p != '"') {
        return json_fail(jp, "expected string at byte %zu",
                         (size_t)(jp->p - jp->base));
    }
    jp->p++;
    da_buf b;
    da_buf_init(&b);
    while (*jp->p) {
        unsigned char c = (unsigned char)*jp->p;
        if (c == '"') {
            jp->p++;
            *out = da_buf_detach(&b);
            return 0;
        }
        if (c == '\\') {
            jp->p++;
            if (!*jp->p) {
                break;
            }
            char esc = *jp->p++;
            switch (esc) {
            case '"':
                da_buf_putc(&b, '"');
                break;
            case '\\':
                da_buf_putc(&b, '\\');
                break;
            case '/':
                da_buf_putc(&b, '/');
                break;
            case 'b':
                da_buf_putc(&b, '\b');
                break;
            case 'f':
                da_buf_putc(&b, '\f');
                break;
            case 'n':
                da_buf_putc(&b, '\n');
                break;
            case 'r':
                da_buf_putc(&b, '\r');
                break;
            case 't':
                da_buf_putc(&b, '\t');
                break;
            case 'u': {
                unsigned cp = 0;
                if (json_hex4(jp, &cp) != 0) {
                    da_buf_free(&b);
                    return -1;
                }
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (jp->p[0] != '\\' || jp->p[1] != 'u') {
                        da_buf_free(&b);
                        return json_fail(jp,
                                         "unpaired high surrogate at byte %zu",
                                         (size_t)(jp->p - jp->base));
                    }
                    jp->p += 2;
                    unsigned low = 0;
                    if (json_hex4(jp, &low) != 0) {
                        da_buf_free(&b);
                        return -1;
                    }
                    if (low < 0xdc00 || low > 0xdfff) {
                        da_buf_free(&b);
                        return json_fail(jp,
                                         "invalid low surrogate at byte %zu",
                                         (size_t)(jp->p - jp->base));
                    }
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                    da_buf_free(&b);
                    return json_fail(jp, "unpaired low surrogate at byte %zu",
                                     (size_t)(jp->p - jp->base));
                }
                utf8_put(&b, cp);
                break;
            }
            default:
                da_buf_free(&b);
                return json_fail(jp, "invalid escape at byte %zu",
                                 (size_t)(jp->p - 1 - jp->base));
            }
            continue;
        }
        if (c < 0x20) {
            da_buf_free(&b);
            return json_fail(jp, "control character in string at byte %zu",
                             (size_t)(jp->p - jp->base));
        }
        da_buf_putc(&b, (char)c);
        jp->p++;
    }
    da_buf_free(&b);
    return json_fail(jp, "unterminated string at byte %zu",
                     (size_t)(jp->p - jp->base));
}

static int json_parse_number(json_parser *jp, da_value **out) {
    const char *start = jp->p;
    int negative = 0;
    if (*jp->p == '-') {
        negative = 1;
        jp->p++;
    }
    if (*jp->p == '0') {
        jp->p++;
    } else if (*jp->p >= '1' && *jp->p <= '9') {
        while (isdigit((unsigned char)*jp->p)) {
            jp->p++;
        }
    } else {
        return json_fail(jp, "invalid number at byte %zu",
                         (size_t)(start - jp->base));
    }
    int real = 0;
    if (*jp->p == '.') {
        real = 1;
        jp->p++;
        if (!isdigit((unsigned char)*jp->p)) {
            return json_fail(jp, "invalid number at byte %zu",
                             (size_t)(start - jp->base));
        }
        while (isdigit((unsigned char)*jp->p)) {
            jp->p++;
        }
    }
    if (*jp->p == 'e' || *jp->p == 'E') {
        real = 1;
        jp->p++;
        if (*jp->p == '+' || *jp->p == '-') {
            jp->p++;
        }
        if (!isdigit((unsigned char)*jp->p)) {
            return json_fail(jp, "invalid exponent at byte %zu",
                             (size_t)(start - jp->base));
        }
        while (isdigit((unsigned char)*jp->p)) {
            jp->p++;
        }
    }
    char *token = da_xstrndup(start, (size_t)(jp->p - start));
    errno = 0;
    if (real) {
        char *end = NULL;
        double d = strtod(token, &end);
        if (errno == ERANGE || !end || *end != '\0') {
            free(token);
            return json_fail(jp, "invalid number at byte %zu",
                             (size_t)(start - jp->base));
        }
        *out = da_v_real(d);
    } else if (negative) {
        char *end = NULL;
        long long value = strtoll(token, &end, 10);
        if (errno == ERANGE || !end || *end != '\0') {
            char *dend = NULL;
            double d = strtod(token, &dend);
            if (errno == ERANGE || !dend || *dend != '\0') {
                free(token);
                return json_fail(jp, "number out of range at byte %zu",
                                 (size_t)(start - jp->base));
            }
            *out = da_v_real(d);
        } else {
            *out = da_v_int(value);
        }
    } else {
        char *end = NULL;
        unsigned long long value = strtoull(token, &end, 10);
        if (errno == ERANGE || !end || *end != '\0') {
            char *dend = NULL;
            double d = strtod(token, &dend);
            if (errno == ERANGE || !dend || *dend != '\0') {
                free(token);
                return json_fail(jp, "number out of range at byte %zu",
                                 (size_t)(start - jp->base));
            }
            *out = da_v_real(d);
        } else {
            *out = da_v_uint(value);
        }
    }
    free(token);
    return 0;
}

static int json_parse_value(json_parser *jp, da_value **out);

static int json_parse_array(json_parser *jp, da_value **out) {
    jp->p++;
    da_value *array = da_v_array();
    json_skip_ws(jp);
    if (*jp->p == ']') {
        jp->p++;
        *out = array;
        return 0;
    }
    for (;;) {
        da_value *item = NULL;
        if (json_parse_value(jp, &item) != 0) {
            da_v_free(array);
            return -1;
        }
        da_v_arr_push(array, item);
        json_skip_ws(jp);
        if (*jp->p == ',') {
            jp->p++;
            json_skip_ws(jp);
            continue;
        }
        if (*jp->p == ']') {
            jp->p++;
            *out = array;
            return 0;
        }
        da_v_free(array);
        return json_fail(jp, "expected ',' or ']' at byte %zu",
                         (size_t)(jp->p - jp->base));
    }
}

static int json_parse_object(json_parser *jp, da_value **out) {
    jp->p++;
    da_value *object = da_v_object();
    json_skip_ws(jp);
    if (*jp->p == '}') {
        jp->p++;
        *out = object;
        return 0;
    }
    for (;;) {
        char *key = NULL;
        if (json_parse_string(jp, &key) != 0) {
            da_v_free(object);
            return -1;
        }
        json_skip_ws(jp);
        if (*jp->p != ':') {
            free(key);
            da_v_free(object);
            return json_fail(jp, "expected ':' at byte %zu",
                             (size_t)(jp->p - jp->base));
        }
        jp->p++;
        json_skip_ws(jp);
        da_value *value = NULL;
        if (json_parse_value(jp, &value) != 0) {
            free(key);
            da_v_free(object);
            return -1;
        }
        da_v_obj_set(object, key, value);
        free(key);
        json_skip_ws(jp);
        if (*jp->p == ',') {
            jp->p++;
            json_skip_ws(jp);
            continue;
        }
        if (*jp->p == '}') {
            jp->p++;
            *out = object;
            return 0;
        }
        da_v_free(object);
        return json_fail(jp, "expected ',' or '}' at byte %zu",
                         (size_t)(jp->p - jp->base));
    }
}

static int json_parse_value(json_parser *jp, da_value **out) {
    if (++jp->depth > 128) {
        return json_fail(jp, "nesting too deep at byte %zu",
                         (size_t)(jp->p - jp->base));
    }
    int rc = 0;
    json_skip_ws(jp);
    switch (*jp->p) {
    case '\0':
        rc = json_fail(jp, "unexpected end of input at byte %zu",
                       (size_t)(jp->p - jp->base));
        break;
    case 'n':
        if (strncmp(jp->p, "null", 4) == 0) {
            jp->p += 4;
            *out = da_v_null();
        } else {
            rc = json_fail(jp, "invalid literal at byte %zu",
                           (size_t)(jp->p - jp->base));
        }
        break;
    case 't':
        if (strncmp(jp->p, "true", 4) == 0) {
            jp->p += 4;
            *out = da_v_bool(1);
        } else {
            rc = json_fail(jp, "invalid literal at byte %zu",
                           (size_t)(jp->p - jp->base));
        }
        break;
    case 'f':
        if (strncmp(jp->p, "false", 5) == 0) {
            jp->p += 5;
            *out = da_v_bool(0);
        } else {
            rc = json_fail(jp, "invalid literal at byte %zu",
                           (size_t)(jp->p - jp->base));
        }
        break;
    case '"': {
        char *text = NULL;
        if (json_parse_string(jp, &text) != 0) {
            rc = -1;
        } else {
            *out = da_v_str(text);
            free(text);
        }
        break;
    }
    case '[':
        rc = json_parse_array(jp, out);
        break;
    case '{':
        rc = json_parse_object(jp, out);
        break;
    default:
        if (*jp->p == '-' || isdigit((unsigned char)*jp->p)) {
            rc = json_parse_number(jp, out);
        } else {
            rc = json_fail(jp, "expected value at byte %zu",
                           (size_t)(jp->p - jp->base));
        }
        break;
    }
    jp->depth--;
    return rc;
}

da_value *da_v_parse_json(const char *text, char *err, size_t errsz) {
    json_parser jp;
    jp.base = text ? text : "";
    jp.p = jp.base;
    jp.err = err;
    jp.errsz = errsz;
    jp.depth = 0;
    da_value *value = NULL;
    if (json_parse_value(&jp, &value) != 0) {
        return NULL;
    }
    json_skip_ws(&jp);
    if (*jp.p != '\0') {
        json_fail(&jp, "trailing characters at byte %zu",
                  (size_t)(jp.p - jp.base));
        da_v_free(value);
        return NULL;
    }
    return value;
}
