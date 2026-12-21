#include "da_engine.h"

#include "da_util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *HELP_TEXT =
    "Driver-stack analyzer for Linux and containers with a native C collector\n"
    "\n"
    "Usage: driveranalyzer <COMMAND> [OPTIONS]\n"
    "\n"
    "Commands:\n"
    "  devices                     List configured analyzers\n"
    "  analyze sources             Show collector commands for a platform\n"
    "  analyze linux               Collect from the local Linux driver stack\n"
    "  analyze container <NAME>    Collect from a running container\n"
    "  analyze files <DIR>         Replay a saved evidence bundle\n"
    "  analyze demo                Collect from the bundled fixture\n"
    "  analyze summary|modules|pci|bindings|logs\n"
    "  run <SCENARIO>              Run a YAML analysis scenario\n"
    "  report <INPUT>              Convert a JSON envelope to Markdown or CSV\n"
    "\n"
    "Options:\n"
    "  --config <PATH>             Config file for configured analyzers\n"
    "  --instrument <NAME>         Configured analyzer (default: mockanalyze)\n"
    "  --format <FORMAT>           json|yaml|csv, or md|csv for report\n"
    "  --out <PATH>                Write output to a file\n"
    "  --window <WINDOW>           Log window, e.g. 1h or 24h\n"
    "  --host <HOST>               Host label\n"
    "  --native                    Use the native C collector\n"
    "  --dump <PATH>               Write collected native events to a dump\n"
    "  --replay <PATH>             Replay a native event dump\n";

static void print_help(FILE *out) {
    fputs(HELP_TEXT, out);
}

static int match_opt_value(int argc, char **argv, int *i, const char *name,
                           const char **out, char *err, size_t errsz) {
    const char *arg = argv[*i];
    size_t n = strlen(name);
    if (strcmp(arg, name) == 0) {
        if (*i + 1 >= argc) {
            da_set_error(err, errsz, "config: missing value for %s", name);
            return -1;
        }
        *out = argv[++(*i)];
        return 1;
    }
    if (strncmp(arg, name, n) == 0 && arg[n] == '=') {
        *out = arg + n + 1;
        return 1;
    }
    return 0;
}

static int parse_output_format(const char *text, da_output_format *out,
                               char *err, size_t errsz) {
    if (strcmp(text, "json") == 0) {
        *out = DA_OUTPUT_JSON;
    } else if (strcmp(text, "yaml") == 0) {
        *out = DA_OUTPUT_YAML;
    } else if (strcmp(text, "csv") == 0) {
        *out = DA_OUTPUT_CSV;
    } else {
        da_set_error(err, errsz,
                     "config: invalid value '%s' for --format (use json, yaml, "
                     "or csv)",
                     text);
        return -1;
    }
    return 0;
}

static int parse_platform_arg(const char *text, da_platform *out, char *err,
                              size_t errsz) {
    if (strcmp(text, "linux") == 0) {
        *out = DA_PLATFORM_LINUX;
        return 0;
    }
    if (strcmp(text, "container") == 0) {
        *out = DA_PLATFORM_CONTAINER;
        return 0;
    }
    da_set_error(err, errsz,
                 "config: invalid value '%s' for --platform (use linux or "
                 "container)",
                 text);
    return -1;
}

static int load_config_opt(const char *path, da_lab_config *cfg, char *err,
                           size_t errsz) {
    if (path) {
        return da_lab_config_load(path, cfg, err, errsz);
    }
    return da_lab_config_default(cfg, err, errsz);
}

static int emit_snapshot(da_analyzer *analyzer, const char *command,
                         const char *op, da_output_format format,
                         const char *out_path, char *err, size_t errsz) {
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    if (da_analyzer_snapshot(analyzer, &snap, err, errsz) != 0) {
        return -1;
    }
    const char *host = snap.host ? snap.host : "";
    da_log_event_vec logs;
    da_log_event_vec_init(&logs);
    da_finding_logs(host, op, snap.findings, snap.findings_len, &logs);
    da_value *data = da_snapshot_to_value(&snap);
    da_value *envelope = da_envelope_ok(command, host, data, &logs);
    int rc = da_emit_value(envelope, format, out_path, err, errsz);
    da_v_free(envelope);
    da_log_event_vec_free(&logs);
    da_snapshot_free(&snap);
    return rc;
}

static int run_devices(int argc, char **argv, int start, char *err,
                       size_t errsz) {
    const char *config_path = NULL;
    for (int i = start; i < argc; i++) {
        int matched =
            match_opt_value(argc, argv, &i, "--config", &config_path, err,
                            errsz);
        if (matched < 0) {
            return -1;
        }
        if (!matched) {
            da_set_error(err, errsz, "config: unexpected argument '%s'", argv[i]);
            return -1;
        }
    }
    da_lab_config cfg;
    if (load_config_opt(config_path, &cfg, err, errsz) != 0) {
        return -1;
    }
    size_t count = cfg.len;
    const da_instrument_config **items =
        da_xcalloc(count ? count : 1, sizeof *items);
    for (size_t i = 0; i < count; i++) {
        items[i] = &cfg.instruments[i];
    }
    /* Insertion sort keeps the small configured instrument list sorted. */
    for (size_t i = 1; i < count; i++) {
        const da_instrument_config *key = items[i];
        size_t j = i;
        while (j > 0 && strcmp(items[j - 1]->name, key->name) > 0) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = key;
    }
    da_value *data = da_v_array();
    for (size_t i = 0; i < count; i++) {
        da_value *entry = da_v_object();
        da_v_obj_set_str(entry, "name", items[i]->name);
        da_v_obj_set_str(entry, "kind",
                         da_instrument_kind_name(items[i]->kind));
        da_v_arr_push(data, entry);
    }
    free(items);
    da_lab_config_free(&cfg);
    da_value *envelope = da_envelope_ok("devices", "config", data, NULL);
    int rc = da_emit_value(envelope, DA_OUTPUT_JSON, NULL, err, errsz);
    da_v_free(envelope);
    return rc;
}

static int run_analyze_sources(int argc, char **argv, int start, char *err,
                               size_t errsz) {
    da_platform platform = DA_PLATFORM_LINUX;
    const char *container = NULL;
    for (int i = start; i < argc; i++) {
        const char *value = NULL;
        int matched =
            match_opt_value(argc, argv, &i, "--platform", &value, err, errsz);
        if (matched < 0) {
            return -1;
        }
        if (matched) {
            if (parse_platform_arg(value, &platform, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        matched =
            match_opt_value(argc, argv, &i, "--container", &container, err,
                            errsz);
        if (matched < 0) {
            return -1;
        }
        if (!matched) {
            da_set_error(err, errsz, "config: unexpected argument '%s'", argv[i]);
            return -1;
        }
    }
    da_value *data = da_v_object();
    da_v_obj_set_str(data, "platform", da_platform_name(platform));
    da_v_obj_set_str(data, "window",
                     "number followed by m/h/d, e.g. 1h or 24h");
    da_v_obj_set(data, "sources", da_sources_list_value(platform, container));

    da_value *snapshot_fields = da_v_array();
    static const char *const fields[] = {
        "host",      "platform", "collected_at", "window", "sources",
        "modules",   "bindings", "logs",         "findings", "graph"};
    for (size_t i = 0; i < DA_ARRAY_LEN(fields); i++) {
        da_v_arr_push(snapshot_fields, da_v_str(fields[i]));
    }
    da_v_obj_set(data, "snapshot_fields", snapshot_fields);

    da_value *finding_codes = da_v_array();
    static const char *const codes[] = {
        "source_unavailable", "driver_log_error", "driver_unbound",
        "module_cycle"};
    for (size_t i = 0; i < DA_ARRAY_LEN(codes); i++) {
        da_v_arr_push(finding_codes, da_v_str(codes[i]));
    }
    da_v_obj_set(data, "finding_codes", finding_codes);

    da_value *evidence_files = da_v_array();
    static const char *const files[] = {"modules.txt", "lsusb.txt",
                                        "lspci.txt", "dmesg.txt"};
    for (size_t i = 0; i < DA_ARRAY_LEN(files); i++) {
        da_v_arr_push(evidence_files, da_v_str(files[i]));
    }
    da_v_obj_set(data, "evidence_files", evidence_files);

    da_value *envelope =
        da_envelope_ok("analyze sources", "driver-stack", data, NULL);
    int rc = da_emit_value(envelope, DA_OUTPUT_JSON, NULL, err, errsz);
    da_v_free(envelope);
    return rc;
}

static int run_analyze_linux(int argc, char **argv, int start, char *err,
                             size_t errsz) {
    const char *window = "1h";
    const char *host = "localhost";
    const char *dump = NULL;
    const char *replay = NULL;
    const char *out_path = NULL;
    da_output_format format = DA_OUTPUT_JSON;
    int native = 0;
    for (int i = start; i < argc; i++) {
        const char *value = NULL;
        int matched;
        if (strcmp(argv[i], "--native") == 0) {
            native = 1;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--window", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            window = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--host", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            host = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--dump", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            dump = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--replay", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            replay = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--format", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_output_format(value, &format, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--out", &out_path, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            continue;
        }
        da_set_error(err, errsz, "config: unexpected argument '%s'", argv[i]);
        return -1;
    }
    if (dump && !native && !replay) {
        da_set_error(err, errsz, "config: --dump requires --native");
        return -1;
    }
    da_analyzer analyzer;
    if (native || replay) {
        if (da_analyzer_native(&analyzer, window, host, replay, dump, err,
                               errsz) != 0) {
            return -1;
        }
    } else if (da_analyzer_linux(&analyzer, window, host, err, errsz) != 0) {
        return -1;
    }
    int rc = emit_snapshot(&analyzer, "analyze linux", "analyze_linux", format,
                           out_path, err, errsz);
    da_analyzer_free(&analyzer);
    return rc;
}

static int run_analyze_container(int argc, char **argv, int start, char *err,
                                 size_t errsz) {
    const char *name = NULL;
    const char *window = "1h";
    const char *out_path = NULL;
    da_output_format format = DA_OUTPUT_JSON;
    for (int i = start; i < argc; i++) {
        const char *value = NULL;
        int matched;
        if ((matched = match_opt_value(argc, argv, &i, "--window", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            window = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--format", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_output_format(value, &format, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--out", &out_path, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            continue;
        }
        if (argv[i][0] == '-') {
            da_set_error(err, errsz, "config: unexpected argument '%s'",
                         argv[i]);
            return -1;
        }
        if (name) {
            da_set_error(err, errsz, "config: unexpected argument '%s'",
                         argv[i]);
            return -1;
        }
        name = argv[i];
    }
    if (!name) {
        da_set_error(err, errsz, "config: container name is required");
        return -1;
    }
    da_analyzer analyzer;
    if (da_analyzer_container(&analyzer, name, window, err, errsz) != 0) {
        return -1;
    }
    int rc = emit_snapshot(&analyzer, "analyze container", "analyze_container",
                           format, out_path, err, errsz);
    da_analyzer_free(&analyzer);
    return rc;
}

static int run_analyze_files(int argc, char **argv, int start, char *err,
                             size_t errsz) {
    const char *dir = NULL;
    const char *host = "bundle";
    const char *out_path = NULL;
    da_platform platform = DA_PLATFORM_LINUX;
    da_output_format format = DA_OUTPUT_JSON;
    for (int i = start; i < argc; i++) {
        const char *value = NULL;
        int matched;
        if ((matched = match_opt_value(argc, argv, &i, "--platform", &value,
                                       err, errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_platform_arg(value, &platform, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--host", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            host = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--format", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_output_format(value, &format, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--out", &out_path, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            continue;
        }
        if (argv[i][0] == '-' || dir) {
            da_set_error(err, errsz, "config: unexpected argument '%s'",
                         argv[i]);
            return -1;
        }
        dir = argv[i];
    }
    if (!dir) {
        da_set_error(err, errsz, "config: bundle directory is required");
        return -1;
    }
    da_analyzer analyzer;
    da_analyzer_files(&analyzer, dir, host, platform);
    int rc = emit_snapshot(&analyzer, "analyze files", "analyze_files", format,
                           out_path, err, errsz);
    da_analyzer_free(&analyzer);
    return rc;
}

static int run_analyze_demo(int argc, char **argv, int start, char *err,
                            size_t errsz) {
    const char *host = "mock-host";
    const char *out_path = NULL;
    da_platform platform = DA_PLATFORM_LINUX;
    da_output_format format = DA_OUTPUT_JSON;
    for (int i = start; i < argc; i++) {
        const char *value = NULL;
        int matched;
        if ((matched = match_opt_value(argc, argv, &i, "--platform", &value,
                                       err, errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_platform_arg(value, &platform, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--host", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            host = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--format", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_output_format(value, &format, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--out", &out_path, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            continue;
        }
        da_set_error(err, errsz, "config: unexpected argument '%s'", argv[i]);
        return -1;
    }
    da_analyzer analyzer;
    da_analyzer_mock(&analyzer, host, platform);
    int rc = emit_snapshot(&analyzer, "analyze demo", "analyze_demo", format,
                           out_path, err, errsz);
    da_analyzer_free(&analyzer);
    return rc;
}

static da_value *collect_view_data(const char *op, const da_snapshot *snap) {
    if (strcmp(op, "analyze_summary") == 0) {
        return da_snapshot_to_value(snap);
    }
    if (strcmp(op, "analyze_modules") == 0) {
        return da_modules_payload(snap);
    }
    if (strcmp(op, "analyze_pci") == 0) {
        return da_pci_payload(snap);
    }
    if (strcmp(op, "analyze_bindings") == 0) {
        return da_bindings_payload(snap);
    }
    return da_logs_payload(snap);
}

static int run_collect(const char *command, const char *op, int argc,
                       char **argv, int start, char *err, size_t errsz) {
    const char *instrument = "mockanalyze";
    const char *config_path = NULL;
    const char *out_path = NULL;
    da_output_format format = DA_OUTPUT_JSON;
    for (int i = start; i < argc; i++) {
        const char *value = NULL;
        int matched;
        if ((matched = match_opt_value(argc, argv, &i, "--instrument", &value,
                                       err, errsz)) < 0) {
            return -1;
        }
        if (matched) {
            instrument = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--config", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            config_path = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--format", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_output_format(value, &format, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--out", &out_path, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            continue;
        }
        da_set_error(err, errsz, "config: unexpected argument '%s'", argv[i]);
        return -1;
    }
    da_lab_config cfg;
    if (load_config_opt(config_path, &cfg, err, errsz) != 0) {
        return -1;
    }
    da_analyzer analyzer;
    if (da_analyzer_from_config(&cfg, instrument, &analyzer, err, errsz) != 0) {
        da_lab_config_free(&cfg);
        return -1;
    }
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    if (da_analyzer_snapshot(&analyzer, &snap, err, errsz) != 0) {
        da_analyzer_free(&analyzer);
        da_lab_config_free(&cfg);
        return -1;
    }
    da_analyzer_free(&analyzer);
    da_lab_config_free(&cfg);

    const char *host = snap.host ? snap.host : "";
    da_log_event_vec logs;
    da_log_event_vec_init(&logs);
    da_finding_logs(host, op, snap.findings, snap.findings_len, &logs);
    da_value *data = collect_view_data(op, &snap);
    da_value *envelope = da_envelope_ok(command, host, data, &logs);
    int rc = da_emit_value(envelope, format, out_path, err, errsz);
    da_v_free(envelope);
    da_log_event_vec_free(&logs);
    da_snapshot_free(&snap);
    return rc;
}

static int run_analyze(int argc, char **argv, char *err, size_t errsz) {
    if (argc < 3) {
        da_set_error(err, errsz, "config: missing analyze subcommand");
        return -1;
    }
    const char *sub = argv[2];
    if (strcmp(sub, "sources") == 0) {
        return run_analyze_sources(argc, argv, 3, err, errsz);
    }
    if (strcmp(sub, "linux") == 0) {
        return run_analyze_linux(argc, argv, 3, err, errsz);
    }
    if (strcmp(sub, "container") == 0) {
        return run_analyze_container(argc, argv, 3, err, errsz);
    }
    if (strcmp(sub, "files") == 0) {
        return run_analyze_files(argc, argv, 3, err, errsz);
    }
    if (strcmp(sub, "demo") == 0) {
        return run_analyze_demo(argc, argv, 3, err, errsz);
    }
    if (strcmp(sub, "summary") == 0) {
        return run_collect("analyze summary", "analyze_summary", argc, argv, 3,
                           err, errsz);
    }
    if (strcmp(sub, "modules") == 0) {
        return run_collect("analyze modules", "analyze_modules", argc, argv, 3,
                           err, errsz);
    }
    if (strcmp(sub, "pci") == 0) {
        return run_collect("analyze pci", "analyze_pci", argc, argv, 3, err,
                           errsz);
    }
    if (strcmp(sub, "bindings") == 0) {
        return run_collect("analyze bindings", "analyze_bindings", argc, argv, 3,
                           err, errsz);
    }
    if (strcmp(sub, "logs") == 0) {
        return run_collect("analyze logs", "analyze_logs", argc, argv, 3, err,
                           errsz);
    }
    da_set_error(err, errsz, "config: unknown analyze subcommand '%s'", sub);
    return -1;
}

static int run_scenario(int argc, char **argv, char *err, size_t errsz) {
    const char *path = NULL;
    const char *config_path = NULL;
    const char *out_path = NULL;
    da_output_format format = DA_OUTPUT_JSON;
    for (int i = 2; i < argc; i++) {
        const char *value = NULL;
        int matched;
        if ((matched = match_opt_value(argc, argv, &i, "--config", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            config_path = value;
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--format", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (parse_output_format(value, &format, err, errsz) != 0) {
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--out", &out_path, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            continue;
        }
        if (argv[i][0] == '-' || path) {
            da_set_error(err, errsz, "config: unexpected argument '%s'",
                         argv[i]);
            return -1;
        }
        path = argv[i];
    }
    if (!path) {
        da_set_error(err, errsz, "config: scenario path is required");
        return -1;
    }
    da_scenario scenario;
    if (da_scenario_load(path, &scenario, err, errsz) != 0) {
        return -1;
    }
    da_lab_config cfg;
    if (load_config_opt(config_path, &cfg, err, errsz) != 0) {
        da_scenario_free(&scenario);
        return -1;
    }
    da_scenario_result result;
    if (da_scenario_run(&cfg, &scenario, &result, err, errsz) != 0) {
        da_lab_config_free(&cfg);
        da_scenario_free(&scenario);
        return -1;
    }
    da_value *data = da_scenario_result_to_value(&result);
    da_value *envelope = da_envelope_ok("run", scenario.name, data, NULL);
    int rc = da_emit_value(envelope, format, out_path, err, errsz);
    da_v_free(envelope);
    da_scenario_result_free(&result);
    da_lab_config_free(&cfg);
    da_scenario_free(&scenario);
    return rc;
}

static int emit_report_text(const char *text, const char *out_path, char *err,
                            size_t errsz) {
    if (out_path) {
        return da_write_text(out_path, text, err, errsz);
    }
    size_t len = strlen(text);
    if ((len && fwrite(text, 1, len, stdout) != len) ||
        fputc('\n', stdout) == EOF || fflush(stdout) != 0) {
        da_set_error(err, errsz, "io: stdout: %s", strerror(errno));
        return -1;
    }
    return 0;
}

static int run_report(int argc, char **argv, char *err, size_t errsz) {
    const char *input = NULL;
    const char *out_path = NULL;
    int csv = 0;
    for (int i = 2; i < argc; i++) {
        const char *value = NULL;
        int matched;
        if ((matched = match_opt_value(argc, argv, &i, "--format", &value, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            if (strcmp(value, "md") == 0) {
                csv = 0;
            } else if (strcmp(value, "csv") == 0) {
                csv = 1;
            } else {
                da_set_error(err, errsz,
                             "config: invalid value '%s' for --format (use md "
                             "or csv)",
                             value);
                return -1;
            }
            continue;
        }
        if ((matched = match_opt_value(argc, argv, &i, "--out", &out_path, err,
                                       errsz)) < 0) {
            return -1;
        }
        if (matched) {
            continue;
        }
        if (argv[i][0] == '-' || input) {
            da_set_error(err, errsz, "config: unexpected argument '%s'",
                         argv[i]);
            return -1;
        }
        input = argv[i];
    }
    if (!input) {
        da_set_error(err, errsz, "config: report input path is required");
        return -1;
    }
    char *text = NULL;
    char raw[512];
    raw[0] = '\0';
    if (da_read_text_file(input, &text, raw, sizeof raw) != 0) {
        da_set_error(err, errsz, "io: %s", raw);
        return -1;
    }
    da_value *value = da_v_parse_json(text, err, errsz);
    free(text);
    if (!value) {
        return -1;
    }
    if (csv) {
        char *csv_text = NULL;
        if (da_csv_from_value(value, &csv_text, err, errsz) != 0) {
            da_v_free(value);
            return -1;
        }
        int rc = emit_report_text(csv_text, out_path, err, errsz);
        free(csv_text);
        da_v_free(value);
        return rc;
    }
    char *md = da_markdown_from_value(value, err, errsz);
    da_v_free(value);
    if (!md) {
        return -1;
    }
    int rc = emit_report_text(md, out_path, err, errsz);
    free(md);
    return rc;
}

static int run_cli(int argc, char **argv, char *err, size_t errsz) {
    if (argc < 2) {
        print_help(stderr);
        return 2;
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 ||
        strcmp(cmd, "help") == 0) {
        print_help(stdout);
        return 0;
    }
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-V") == 0) {
        printf("driveranalyzer %s\n", da_version());
        return 0;
    }
    if (strcmp(cmd, "devices") == 0) {
        return run_devices(argc, argv, 2, err, errsz);
    }
    if (strcmp(cmd, "analyze") == 0) {
        return run_analyze(argc, argv, err, errsz);
    }
    if (strcmp(cmd, "run") == 0) {
        return run_scenario(argc, argv, err, errsz);
    }
    if (strcmp(cmd, "report") == 0) {
        return run_report(argc, argv, err, errsz);
    }
    da_set_error(err, errsz, "config: unknown command '%s'", cmd);
    return -1;
}

int main(int argc, char **argv) {
    char err[2048];
    err[0] = '\0';
    int rc = run_cli(argc, argv, err, sizeof err);
    if (rc < 0) {
        da_value *envelope =
            da_error_envelope("driveranalyzer", err[0] ? err : "unknown error");
        char *json = da_v_to_json(envelope, 0);
        printf("%s\n", json);
        free(json);
        da_v_free(envelope);
        return 1;
    }
    return rc;
}
