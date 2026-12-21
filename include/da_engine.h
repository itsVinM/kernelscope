#ifndef DA_ENGINE_H
#define DA_ENGINE_H

#include "da_collector.h"
#include "da_macros.h"
#include "da_value.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DA_SCHEMA_VERSION "driveranalyzer/2"

typedef enum da_platform {
#define DA_PLATFORM_ENUM(name, text) name,
    DA_PLATFORM_LIST(DA_PLATFORM_ENUM)
#undef DA_PLATFORM_ENUM
} da_platform;

typedef enum da_source_key {
#define DA_SOURCE_KEY_ENUM(name, index, source_bit, label) name = (index),
    DA_SOURCE_KEY_LIST(DA_SOURCE_KEY_ENUM)
#undef DA_SOURCE_KEY_ENUM
} da_source_key;

typedef uint32_t da_source_mask;

#define DA_SOURCE_MASK(key) DA_BIT((uint32_t)(key))
#define DA_SOURCE_MASK_LINUX                                                   \
    (DA_SOURCE_MASK(DA_KEY_MODULES) | DA_SOURCE_MASK(DA_KEY_USB) |             \
     DA_SOURCE_MASK(DA_KEY_PCI) | DA_SOURCE_MASK(DA_KEY_KERNEL_LOG))
#define DA_SOURCE_MASK_CONTAINER                                               \
    (DA_SOURCE_MASK(DA_KEY_MODULES) | DA_SOURCE_MASK(DA_KEY_USB) |             \
     DA_SOURCE_MASK(DA_KEY_KERNEL_LOG))
#define DA_SOURCE_MASK_FOR(platform)                                           \
    ((platform) == DA_PLATFORM_CONTAINER ? DA_SOURCE_MASK_CONTAINER            \
                                         : DA_SOURCE_MASK_LINUX)

typedef enum da_severity {
#define DA_SEVERITY_ENUM(name, text) name,
    DA_SEVERITY_LIST(DA_SEVERITY_ENUM)
#undef DA_SEVERITY_ENUM
} da_severity;

typedef enum da_node_kind {
#define DA_NODE_KIND_ENUM(name, text) name,
    DA_NODE_KIND_LIST(DA_NODE_KIND_ENUM)
#undef DA_NODE_KIND_ENUM
} da_node_kind;

typedef enum da_edge_kind {
#define DA_EDGE_KIND_ENUM(name, text) name,
    DA_EDGE_KIND_LIST(DA_EDGE_KIND_ENUM)
#undef DA_EDGE_KIND_ENUM
} da_edge_kind;

typedef enum da_backend {
    DA_BACKEND_LINUX,
    DA_BACKEND_CONTAINER,
    DA_BACKEND_MOCK,
    DA_BACKEND_FILES,
    DA_BACKEND_NATIVE
} da_backend;

typedef enum da_output_format {
    DA_OUTPUT_JSON,
    DA_OUTPUT_YAML,
    DA_OUTPUT_CSV
} da_output_format;

#define DA_ANALYZER_FLAG_NATIVE DA_BIT(0)
#define DA_ANALYZER_FLAG_CACHE_LOADED DA_BIT(1)
#define DA_ANALYZER_FLAG_REPLAY DA_BIT(2)
#define DA_ANALYZER_FLAG_DUMP DA_BIT(3)
#define DA_ANALYZER_FLAG_MOCK DA_BIT(4)

typedef struct da_source_status {
    char *name;
    char *command;
    bool ok;
    size_t records;
    char *error;
} da_source_status;

typedef struct da_module_info {
    char *name;
    uint64_t size;
    uint32_t refs;
    char **used_by;
    size_t used_by_len;
    size_t used_by_cap;
} da_module_info;

typedef struct da_driver_binding {
    char *object;
    char *bus;
    char *class_name;
    char *driver;
    char *vendor_id;
    char *product_id;
    char *product_name;
} da_driver_binding;

typedef struct da_log_record {
    char *timestamp;
    char *process;
    char *subsystem;
    char *category;
    char *message;
} da_log_record;

typedef struct da_finding {
    da_severity severity;
    char *code;
    char *target;
    char *message;
} da_finding;

typedef struct da_graph_node {
    char *id;
    da_node_kind kind;
    char *label;
    char **attr_keys;
    char **attr_values;
    size_t attr_len;
} da_graph_node;

typedef struct da_graph_edge {
    char *from;
    char *to;
    da_edge_kind kind;
} da_graph_edge;

typedef struct da_graph {
    da_graph_node *nodes;
    size_t nodes_len;
    size_t nodes_cap;
    da_graph_edge *edges;
    size_t edges_len;
    size_t edges_cap;
} da_graph;

typedef struct da_snapshot {
    char *host;
    da_platform platform;
    uint64_t collected_at;
    char *window;
    da_source_status *sources;
    size_t sources_len;
    size_t sources_cap;
    da_module_info *modules;
    size_t modules_len;
    size_t modules_cap;
    da_driver_binding *bindings;
    size_t bindings_len;
    size_t bindings_cap;
    da_log_record *logs;
    size_t logs_len;
    size_t logs_cap;
    da_finding *findings;
    size_t findings_len;
    size_t findings_cap;
    da_graph graph;
} da_snapshot;

typedef struct da_log_event {
    uint64_t ts;
    char *level;
    char *target;
    char *op;
    char *message;
} da_log_event;

typedef struct da_log_event_vec {
    da_log_event *items;
    size_t len;
    size_t cap;
} da_log_event_vec;

typedef struct da_native_event da_native_event;

typedef struct da_analyzer {
    da_backend backend;
    da_platform platform;
    char *host;
    char *window;
    char *container;
    char *dir;
    char *replay;
    char *dump;
    uint32_t flags;
    da_native_event *native_cache;
    size_t native_cache_len;
    size_t native_cache_cap;
} da_analyzer;

/* Analyzer constructors and collection. */
int da_analyzer_linux(da_analyzer *a, const char *window, const char *host,
                      char *err, size_t errsz);
int da_analyzer_native(da_analyzer *a, const char *window, const char *host,
                       const char *replay, const char *dump, char *err,
                       size_t errsz);
int da_analyzer_linux_with_native(da_analyzer *a, const char *window,
                                  const char *host, bool native, char *err,
                                  size_t errsz);
int da_analyzer_container(da_analyzer *a, const char *name, const char *window,
                          char *err, size_t errsz);
int da_analyzer_mock(da_analyzer *a, const char *host, da_platform platform);
int da_analyzer_files(da_analyzer *a, const char *dir, const char *host,
                      da_platform platform);
void da_analyzer_free(da_analyzer *a);
const char *da_analyzer_host(const da_analyzer *a);
int da_analyzer_snapshot(da_analyzer *a, da_snapshot *out, char *err,
                         size_t errsz);

/* Platform/source helpers. */
const char *da_severity_name(da_severity severity);
const char *da_platform_name(da_platform platform);
const char *da_source_key_name(da_source_key key);
uint32_t da_source_key_source_bit(da_source_key key);
da_value *da_sources_list_value(da_platform platform, const char *container);

/* Parsers (exposed for tests and evidence-bundle replay). */
int da_parse_modules(const char *text, da_snapshot *snap);
int da_parse_lsusb(const char *text, da_snapshot *snap);
int da_parse_usb_devices_proc(const char *text, da_snapshot *snap);
int da_parse_lspci(const char *text, da_snapshot *snap);
int da_parse_dmesg(const char *text, da_snapshot *snap);
int da_parse_lspci_ids(const char *text, char **vendor, char **product);

/* Snapshot graph/findings and serialization. */
int da_build_graph(const da_snapshot *snap, da_graph *out);
int da_graph_findings(const da_graph *graph, da_finding **out, size_t *len);
da_value *da_snapshot_to_value(const da_snapshot *snap);
da_value *da_modules_payload(const da_snapshot *snap);
da_value *da_pci_payload(const da_snapshot *snap);
da_value *da_bindings_payload(const da_snapshot *snap);
da_value *da_logs_payload(const da_snapshot *snap);
void da_snapshot_free(da_snapshot *snap);

/* Log events and findings helpers. */
void da_log_event_vec_init(da_log_event_vec *v);
void da_log_event_vec_free(da_log_event_vec *v);
void da_log_event_vec_push(da_log_event_vec *v, const char *level,
                           const char *target, const char *op,
                           const char *message);
void da_finding_logs(const char *target, const char *op,
                     const da_finding *findings, size_t findings_len,
                     da_log_event_vec *out);

/* Config. */
typedef enum da_instrument_kind {
#define DA_INSTRUMENT_ENUM(name, text) name,
    DA_INSTRUMENT_KIND_LIST(DA_INSTRUMENT_ENUM)
#undef DA_INSTRUMENT_ENUM
} da_instrument_kind;

typedef struct da_instrument_config {
    char *name;
    da_instrument_kind kind;
    da_platform platform;
    char *window;
    char *host;
    char *container;
    bool native;
    char *dir;
} da_instrument_config;

typedef struct da_lab_config {
    uint32_t schema_version;
    da_instrument_config *instruments;
    size_t len;
    size_t cap;
} da_lab_config;

int da_lab_config_default(da_lab_config *cfg, char *err, size_t errsz);
int da_lab_config_parse(const char *text, da_lab_config *cfg, char *err,
                        size_t errsz);
int da_lab_config_load(const char *path, da_lab_config *cfg, char *err,
                       size_t errsz);
void da_lab_config_free(da_lab_config *cfg);
da_instrument_config *da_lab_config_find(const da_lab_config *cfg,
                                         const char *name);
const char *da_instrument_kind_name(da_instrument_kind kind);
int da_analyzer_from_config(const da_lab_config *cfg, const char *name,
                            da_analyzer *out, char *err, size_t errsz);

/* Scenario. */
typedef struct da_step {
    char *kind;
    char *instrument;
} da_step;

typedef struct da_scenario {
    char *name;
    da_step *steps;
    size_t len;
    size_t cap;
} da_scenario;

typedef struct da_step_result {
    size_t index;
    char *kind;
    bool ok;
    da_value *data;
    char *error;
} da_step_result;

typedef struct da_scenario_result {
    char *name;
    da_step_result *steps;
    size_t len;
    size_t cap;
    da_log_event_vec logs;
} da_scenario_result;

int da_scenario_parse(const char *text, da_scenario *out, char *err,
                      size_t errsz);
int da_scenario_load(const char *path, da_scenario *out, char *err,
                     size_t errsz);
void da_scenario_free(da_scenario *scenario);
int da_scenario_run(const da_lab_config *cfg, const da_scenario *scenario,
                    da_scenario_result *out, char *err, size_t errsz);
da_value *da_scenario_result_to_value(const da_scenario_result *result);
void da_scenario_result_free(da_scenario_result *result);

/* Envelopes and reports. */
da_value *da_envelope_ok(const char *command, const char *target,
                         da_value *data, const da_log_event_vec *logs);
da_value *da_error_envelope(const char *command, const char *error);
int da_emit_value(const da_value *envelope, da_output_format format,
                  const char *out_path, char *err, size_t errsz);
int da_csv_from_value(const da_value *value, char **out, char *err,
                      size_t errsz);
char *da_findings_csv(const da_finding *findings, size_t len, char *err,
                      size_t errsz);
char *da_markdown_from_value(const da_value *value, char *err, size_t errsz);
int da_write_text(const char *path, const char *text, char *err, size_t errsz);

#endif /* DA_ENGINE_H */
