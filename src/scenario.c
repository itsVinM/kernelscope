#include "da_engine.h"

#include "da_util.h"
#include "engine_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const STEP_KINDS[] = {
    "analyze_summary", "analyze_modules", "analyze_pci",
    "analyze_bindings", "analyze_logs"};

static int is_step_kind(const char *kind) {
    for (size_t i = 0; i < DA_ARRAY_LEN(STEP_KINDS); i++) {
        if (strcmp(kind, STEP_KINDS[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int scenario_string(const da_value *object, const char *key,
                           const char *context, char **out, char *err,
                           size_t errsz) {
    if (!object || object->type != DA_V_OBJECT) {
        da_set_error(err, errsz, "yaml: %s: expected a mapping", context);
        return -1;
    }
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

int da_scenario_parse(const char *text, da_scenario *out, char *err,
                      size_t errsz) {
    memset(out, 0, sizeof *out);
    da_value *root = da_v_parse_yaml(text, err, errsz);
    if (!root) {
        return -1;
    }
    if (root->type != DA_V_OBJECT) {
        da_set_error(err, errsz, "yaml: expected a mapping at the document root");
        da_v_free(root);
        return -1;
    }
    if (scenario_string(root, "name", "scenario", &out->name, err, errsz) !=
        0) {
        da_scenario_free(out);
        da_v_free(root);
        return -1;
    }
    da_value *steps = da_v_obj_get(root, "steps");
    if (steps && steps->type != DA_V_ARRAY) {
        da_set_error(err, errsz, "yaml: scenario.steps: expected a sequence");
        da_scenario_free(out);
        da_v_free(root);
        return -1;
    }
    if (steps) {
        for (size_t i = 0; i < da_v_arr_len(steps); i++) {
            da_value *item = da_v_arr_get(steps, i);
            char context[64];
            snprintf(context, sizeof context, "steps[%zu]", i);
            da_step step;
            memset(&step, 0, sizeof step);
            if (scenario_string(item, "kind", context, &step.kind, err,
                                errsz) != 0) {
                da_scenario_free(out);
                da_v_free(root);
                return -1;
            }
            if (!is_step_kind(step.kind)) {
                da_set_error(err, errsz,
                             "yaml: %s.kind: unknown step kind '%s'", context,
                             step.kind);
                free(step.kind);
                da_scenario_free(out);
                da_v_free(root);
                return -1;
            }
            if (scenario_string(item, "instrument", context, &step.instrument,
                                err, errsz) != 0) {
                free(step.kind);
                da_scenario_free(out);
                da_v_free(root);
                return -1;
            }
            DA_VEC_PUSH(out->steps, out->len, out->cap, da_step, step);
        }
    }
    da_v_free(root);
    return 0;
}

int da_scenario_load(const char *path, da_scenario *out, char *err,
                     size_t errsz) {
    char *text = NULL;
    char raw[512];
    raw[0] = '\0';
    if (da_read_text_file(path, &text, raw, sizeof raw) != 0) {
        da_set_error(err, errsz, "io: %s", raw);
        return -1;
    }
    int rc = da_scenario_parse(text, out, err, errsz);
    free(text);
    return rc;
}

void da_scenario_free(da_scenario *scenario) {
    if (!scenario) {
        return;
    }
    free(scenario->name);
    for (size_t i = 0; i < scenario->len; i++) {
        free(scenario->steps[i].kind);
        free(scenario->steps[i].instrument);
    }
    free(scenario->steps);
    memset(scenario, 0, sizeof *scenario);
}

static void scenario_result_push_step(da_scenario_result *result,
                                      da_step_result step) {
    DA_VEC_PUSH(result->steps, result->len, result->cap, da_step_result, step);
}

static void step_failure(da_scenario_result *result, size_t index,
                         const char *kind, const char *error) {
    da_log_event_vec_push(&result->logs, "error", "runner", kind, error);
    da_step_result step;
    memset(&step, 0, sizeof step);
    step.index = index;
    step.kind = da_xstrdup(kind);
    step.ok = false;
    step.error = da_xstrdup(error);
    scenario_result_push_step(result, step);
}

static da_value *step_payload(const char *kind, const da_snapshot *snap) {
    if (strcmp(kind, "analyze_summary") == 0) {
        return da_snapshot_to_value(snap);
    }
    if (strcmp(kind, "analyze_modules") == 0) {
        return da_modules_payload(snap);
    }
    if (strcmp(kind, "analyze_pci") == 0) {
        return da_pci_payload(snap);
    }
    if (strcmp(kind, "analyze_bindings") == 0) {
        return da_bindings_payload(snap);
    }
    return da_logs_payload(snap);
}

int da_scenario_run(const da_lab_config *cfg, const da_scenario *scenario,
                    da_scenario_result *out, char *err, size_t errsz) {
    memset(out, 0, sizeof *out);
    out->name = da_xstrdup(scenario->name);
    da_log_event_vec_init(&out->logs);
    for (size_t i = 0; i < scenario->len; i++) {
        const da_step *step = &scenario->steps[i];
        da_analyzer analyzer;
        char local[2048];
        local[0] = '\0';
        if (da_analyzer_from_config(cfg, step->instrument, &analyzer, local,
                                    sizeof local) != 0) {
            step_failure(out, i, step->kind, local);
            continue;
        }
        da_snapshot snap;
        memset(&snap, 0, sizeof snap);
        if (da_analyzer_snapshot(&analyzer, &snap, local, sizeof local) != 0) {
            da_analyzer_free(&analyzer);
            step_failure(out, i, step->kind,
                         local[0] ? local : "analyze: collection failed");
            continue;
        }
        da_analyzer_free(&analyzer);

        da_log_event_vec step_logs;
        da_log_event_vec_init(&step_logs);
        da_finding_logs(step->instrument, step->kind, snap.findings,
                        snap.findings_len, &step_logs);
        da_log_event_vec_copy(&out->logs, &step_logs);
        da_log_event_vec_free(&step_logs);

        da_step_result result_step;
        memset(&result_step, 0, sizeof result_step);
        result_step.index = i;
        result_step.kind = da_xstrdup(step->kind);
        result_step.ok = true;
        result_step.data = step_payload(step->kind, &snap);
        scenario_result_push_step(out, result_step);
        da_snapshot_free(&snap);
    }
    DA_UNUSED(err);
    DA_UNUSED(errsz);
    return 0;
}

static da_value *scenario_log_value(const da_log_event *e) {
    da_value *v = da_v_object();
    da_v_obj_set_uint(v, "ts", e->ts);
    da_v_obj_set_str(v, "level", e->level ? e->level : "");
    da_v_obj_set_str(v, "target", e->target ? e->target : "");
    da_v_obj_set_str(v, "op", e->op ? e->op : "");
    da_v_obj_set_str(v, "message", e->message ? e->message : "");
    return v;
}

da_value *da_scenario_result_to_value(const da_scenario_result *result) {
    da_value *v = da_v_object();
    da_v_obj_set_str(v, "name", result->name ? result->name : "");
    da_value *steps = da_v_array();
    for (size_t i = 0; i < result->len; i++) {
        const da_step_result *step = &result->steps[i];
        da_value *item = da_v_object();
        da_v_obj_set_uint(item, "index", step->index);
        da_v_obj_set_str(item, "kind", step->kind ? step->kind : "");
        da_v_obj_set_bool(item, "ok", step->ok);
        if (step->data) {
            da_v_obj_set(item, "data", da_v_clone(step->data));
        }
        if (step->error) {
            da_v_obj_set_str(item, "error", step->error);
        }
        da_v_arr_push(steps, item);
    }
    da_v_obj_set(v, "steps", steps);
    da_value *logs = da_v_array();
    for (size_t i = 0; i < result->logs.len; i++) {
        da_v_arr_push(logs, scenario_log_value(&result->logs.items[i]));
    }
    da_v_obj_set(v, "logs", logs);
    return v;
}

void da_scenario_result_free(da_scenario_result *result) {
    if (!result) {
        return;
    }
    free(result->name);
    for (size_t i = 0; i < result->len; i++) {
        da_step_result *step = &result->steps[i];
        free(step->kind);
        da_v_free(step->data);
        free(step->error);
    }
    free(result->steps);
    da_log_event_vec_free(&result->logs);
    memset(result, 0, sizeof *result);
}
