#include "da_value.h"

#include "da_util.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yaml.h>

static int yaml_number_syntax(const char *text) {
    const char *p = text;
    if (*p == '+' || *p == '-') {
        p++;
    }
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
        p++;
        digits++;
    }
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9') {
            p++;
            digits++;
        }
    }
    if (!digits) {
        return 0;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') {
            p++;
        }
        int exp_digits = 0;
        while (*p >= '0' && *p <= '9') {
            p++;
            exp_digits++;
        }
        if (!exp_digits) {
            return 0;
        }
    }
    return *p == '\0';
}

static da_value *yaml_scalar_value(const yaml_node_t *node) {
    const char *text = (const char *)node->data.scalar.value;
    if (node->data.scalar.style != YAML_PLAIN_SCALAR_STYLE) {
        return da_v_strn(text, node->data.scalar.length);
    }
    if (strcmp(text, "null") == 0 || strcmp(text, "Null") == 0 ||
        strcmp(text, "NULL") == 0 || strcmp(text, "~") == 0) {
        return da_v_null();
    }
    if (strcmp(text, "true") == 0 || strcmp(text, "True") == 0 ||
        strcmp(text, "TRUE") == 0) {
        return da_v_bool(1);
    }
    if (strcmp(text, "false") == 0 || strcmp(text, "False") == 0 ||
        strcmp(text, "FALSE") == 0) {
        return da_v_bool(0);
    }
    if (yaml_number_syntax(text)) {
        if (strchr(text, '.') || strchr(text, 'e') || strchr(text, 'E')) {
            errno = 0;
            char *end = NULL;
            double d = strtod(text, &end);
            if (errno != ERANGE && end && *end == '\0') {
                return da_v_real(d);
            }
        } else if (text[0] == '-') {
            errno = 0;
            char *end = NULL;
            long long value = strtoll(text, &end, 10);
            if (errno != ERANGE && end && *end == '\0') {
                return da_v_int(value);
            }
        } else {
            errno = 0;
            char *end = NULL;
            unsigned long long value = strtoull(text, &end, 10);
            if (errno != ERANGE && end && *end == '\0') {
                return da_v_uint(value);
            }
        }
    }
    return da_v_strn(text, node->data.scalar.length);
}

static da_value *yaml_node_value(yaml_document_t *doc, yaml_node_t *node,
                                 int depth, char *err, size_t errsz) {
    if (!node) {
        return da_v_null();
    }
    if (depth > 256) {
        da_set_error(err, errsz, "yaml: nesting too deep");
        return NULL;
    }
    switch (node->type) {
    case YAML_SCALAR_NODE:
        return yaml_scalar_value(node);
    case YAML_SEQUENCE_NODE: {
        da_value *array = da_v_array();
        for (yaml_node_item_t *item = node->data.sequence.items.start;
             item < node->data.sequence.items.top; item++) {
            yaml_node_t *child = yaml_document_get_node(doc, *item);
            da_value *value = yaml_node_value(doc, child, depth + 1, err, errsz);
            if (!value) {
                da_v_free(array);
                return NULL;
            }
            da_v_arr_push(array, value);
        }
        return array;
    }
    case YAML_MAPPING_NODE: {
        da_value *object = da_v_object();
        for (yaml_node_pair_t *pair = node->data.mapping.pairs.start;
             pair < node->data.mapping.pairs.top; pair++) {
            yaml_node_t *key_node = yaml_document_get_node(doc, pair->key);
            if (!key_node || key_node->type != YAML_SCALAR_NODE) {
                da_v_free(object);
                da_set_error(err, errsz,
                             "yaml: mapping keys must be scalar values");
                return NULL;
            }
            const char *key = (const char *)key_node->data.scalar.value;
            yaml_node_t *value_node =
                yaml_document_get_node(doc, pair->value);
            da_value *value =
                yaml_node_value(doc, value_node, depth + 1, err, errsz);
            if (!value) {
                da_v_free(object);
                return NULL;
            }
            da_v_obj_set(object, key, value);
        }
        return object;
    }
    case YAML_NO_NODE:
    default:
        return da_v_null();
    }
}

da_value *da_v_parse_yaml(const char *text, char *err, size_t errsz) {
    yaml_parser_t parser;
    if (!yaml_parser_initialize(&parser)) {
        da_set_error(err, errsz, "yaml: failed to initialize parser");
        return NULL;
    }
    yaml_parser_set_input_string(&parser, (const unsigned char *)(text ? text : ""),
                                 text ? strlen(text) : 0);
    yaml_document_t doc;
    if (!yaml_parser_load(&parser, &doc)) {
        const char *problem = parser.problem ? parser.problem : "parse error";
        da_set_error(err, errsz, "yaml: %s at line %lu column %lu", problem,
                     (unsigned long)(parser.problem_mark.line + 1),
                     (unsigned long)(parser.problem_mark.column + 1));
        yaml_parser_delete(&parser);
        return NULL;
    }
    yaml_node_t *root = yaml_document_get_root_node(&doc);
    da_value *value = yaml_node_value(&doc, root, 0, err, errsz);
    yaml_document_delete(&doc);
    yaml_parser_delete(&parser);
    return value;
}

static int yaml_plain_safe(const char *text) {
    if (!*text) {
        return 0;
    }
    unsigned char first = (unsigned char)text[0];
    unsigned char last = (unsigned char)text[strlen(text) - 1];
    if (da_is_space(first) || da_is_space(last)) {
        return 0;
    }
    if (strchr("-?:,[]{}#&*!|>'\"%@`", first)) {
        return 0;
    }
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p < 0x20 || *p == 0x7f || *p == '\n' || *p == '\r' ||
            *p == '\t') {
            return 0;
        }
        if (strchr("[]{}&*!|>'\"%@`", *p)) {
            return 0;
        }
    }
    if (strstr(text, ": ") || strstr(text, " #") || strstr(text, "\t") ||
        text[strlen(text) - 1] == ':') {
        return 0;
    }
    if (strcmp(text, "~") == 0 || strcmp(text, "null") == 0 ||
        strcmp(text, "Null") == 0 || strcmp(text, "NULL") == 0 ||
        strcmp(text, "true") == 0 || strcmp(text, "True") == 0 ||
        strcmp(text, "TRUE") == 0 || strcmp(text, "false") == 0 ||
        strcmp(text, "False") == 0 || strcmp(text, "FALSE") == 0 ||
        yaml_number_syntax(text)) {
        return 0;
    }
    return 1;
}

static void yaml_quoted(da_buf *b, const char *text) {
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
            if (*p < 0x20 || *p == 0x7f) {
                da_buf_printf(b, "\\u%04x", *p);
            } else {
                da_buf_putc(b, (char)*p);
            }
            break;
        }
    }
    da_buf_putc(b, '"');
}

static void yaml_scalar(da_buf *b, const da_value *v) {
    switch (v->type) {
    case DA_V_NULL:
        da_buf_puts(b, "null");
        break;
    case DA_V_BOOL:
        da_buf_puts(b, v->as.boolean ? "true" : "false");
        break;
    case DA_V_NUMBER:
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
            if (!strchr(tmp, '.') && !strchr(tmp, 'e') && !strchr(tmp, 'E')) {
                da_buf_puts(b, tmp);
                da_buf_puts(b, ".0");
            } else {
                da_buf_puts(b, tmp);
            }
            break;
        }
        }
        break;
    case DA_V_STRING:
        if (yaml_plain_safe(v->as.string)) {
            da_buf_puts(b, v->as.string);
        } else {
            yaml_quoted(b, v->as.string);
        }
        break;
    case DA_V_ARRAY:
        da_buf_puts(b, "[]");
        break;
    case DA_V_OBJECT:
        da_buf_puts(b, "{}");
        break;
    }
}

static int yaml_is_empty_container(const da_value *v) {
    return (v->type == DA_V_ARRAY && v->as.array.len == 0) ||
           (v->type == DA_V_OBJECT && v->as.object.len == 0);
}

static void yaml_emit_node(da_buf *b, const da_value *v, int indent);

static void yaml_indent(da_buf *b, int indent) {
    for (int i = 0; i < indent; i++) {
        da_buf_putc(b, ' ');
    }
}

static void yaml_emit_object(da_buf *b, const da_value *v, int indent,
                             int inline_first) {
    for (size_t i = 0; i < v->as.object.len; i++) {
        if (!(inline_first && i == 0)) {
            yaml_indent(b, indent);
        }
        const char *key = v->as.object.pairs[i].key;
        if (yaml_plain_safe(key)) {
            da_buf_puts(b, key);
        } else {
            yaml_quoted(b, key);
        }
        da_buf_puts(b, ":");
        const da_value *child = v->as.object.pairs[i].value;
        if (child->type != DA_V_ARRAY && child->type != DA_V_OBJECT) {
            da_buf_putc(b, ' ');
            yaml_scalar(b, child);
            da_buf_putc(b, '\n');
        } else if (yaml_is_empty_container(child)) {
            da_buf_putc(b, ' ');
            yaml_scalar(b, child);
            da_buf_putc(b, '\n');
        } else {
            da_buf_putc(b, '\n');
            yaml_emit_node(b, child, indent + 2);
        }
    }
}

static void yaml_emit_array(da_buf *b, const da_value *v, int indent) {
    for (size_t i = 0; i < v->as.array.len; i++) {
        yaml_indent(b, indent);
        da_buf_puts(b, "- ");
        const da_value *child = v->as.array.items[i];
        if (child->type == DA_V_OBJECT && child->as.object.len > 0) {
            yaml_emit_object(b, child, indent + 2, 1);
        } else if (child->type == DA_V_ARRAY && child->as.array.len > 0) {
            da_buf_putc(b, '\n');
            yaml_emit_array(b, child, indent + 2);
        } else {
            yaml_scalar(b, child);
            da_buf_putc(b, '\n');
        }
    }
}

static void yaml_emit_node(da_buf *b, const da_value *v, int indent) {
    if (v->type == DA_V_OBJECT) {
        if (v->as.object.len == 0) {
            yaml_indent(b, indent);
            da_buf_puts(b, "{}\n");
        } else {
            yaml_emit_object(b, v, indent, 0);
        }
    } else if (v->type == DA_V_ARRAY) {
        if (v->as.array.len == 0) {
            yaml_indent(b, indent);
            da_buf_puts(b, "[]\n");
        } else {
            yaml_emit_array(b, v, indent);
        }
    } else {
        yaml_indent(b, indent);
        yaml_scalar(b, v);
        da_buf_putc(b, '\n');
    }
}

char *da_v_to_yaml(const da_value *value) {
    da_buf b;
    da_buf_init(&b);
    if (!value) {
        da_buf_puts(&b, "null\n");
    } else {
        yaml_emit_node(&b, value, 0);
    }
    return da_buf_detach(&b);
}
