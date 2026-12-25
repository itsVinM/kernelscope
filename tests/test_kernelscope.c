#include "da_engine.h"
#include "da_util.h"
#include "da_internal.h"
#include "engine_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            failures++;                                                        \
        }                                                                      \
    } while (0)

#define CHECK_STR(actual, expected)                                            \
    do {                                                                       \
        const char *a_ = (actual);                                             \
        const char *e_ = (expected);                                           \
        if (!a_ || strcmp(a_, e_) != 0) {                                      \
            fprintf(stderr, "FAIL %s:%d: got %s, expected %s\n", __FILE__,     \
                    __LINE__, a_ ? a_ : "(null)", e_ ? e_ : "(null)");         \
            failures++;                                                        \
        }                                                                      \
    } while (0)

#define CHECK_U64(actual, expected)                                            \
    do {                                                                       \
        uint64_t a_ = (uint64_t)(actual);                                      \
        uint64_t e_ = (uint64_t)(expected);                                    \
        if (a_ != e_) {                                                        \
            fprintf(stderr, "FAIL %s:%d: got %llu, expected %llu\n", __FILE__, \
                    __LINE__, (unsigned long long)a_,                          \
                    (unsigned long long)e_);                                   \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static const da_graph_node *find_node(const da_graph *g, const char *id) {
    for (size_t i = 0; i < g->nodes_len; i++) {
        if (strcmp(g->nodes[i].id, id) == 0) {
            return &g->nodes[i];
        }
    }
    return NULL;
}

static const char *node_attr(const da_graph_node *node, const char *key) {
    if (!node) {
        return NULL;
    }
    for (size_t i = 0; i < node->attr_len; i++) {
        if (strcmp(node->attr_keys[i], key) == 0) {
            return node->attr_values[i];
        }
    }
    return NULL;
}

static size_t count_finding_code(const da_snapshot *snap, const char *code) {
    size_t count = 0;
    for (size_t i = 0; i < snap->findings_len; i++) {
        if (snap->findings[i].code &&
            strcmp(snap->findings[i].code, code) == 0) {
            count++;
        }
    }
    return count;
}

static void free_finding_array(da_finding *findings, size_t len) {
    for (size_t i = 0; i < len; i++) {
        free(findings[i].code);
        free(findings[i].target);
        free(findings[i].message);
    }
    free(findings);
}

static int has_edge(const da_graph *g, const char *from, const char *to,
                    da_edge_kind kind) {
    for (size_t i = 0; i < g->edges_len; i++) {
        if (g->edges[i].kind == kind &&
            strcmp(g->edges[i].from, from) == 0 &&
            strcmp(g->edges[i].to, to) == 0) {
            return 1;
        }
    }
    return 0;
}

static void test_parse_modules(void) {
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    const char *text = "Module                  Size  Used by\n"
                       "alpha                  4096  2 beta,gamma\n"
                       "beta                   1024  0 -\n"
                       "gamma                   512  0 Live 0x0000000000000000\n"
                       "broken line\n";
    CHECK(da_parse_modules(text, &snap) == 0);
    CHECK(snap.modules_len == 3);
    if (snap.modules_len == 3) {
        CHECK_STR(snap.modules[0].name, "alpha");
        CHECK_U64(snap.modules[0].size, 4096);
        CHECK_U64(snap.modules[0].refs, 2);
        CHECK(snap.modules[0].used_by_len == 2);
        if (snap.modules[0].used_by_len == 2) {
            CHECK_STR(snap.modules[0].used_by[0], "beta");
            CHECK_STR(snap.modules[0].used_by[1], "gamma");
        }
        CHECK_U64(snap.modules[2].refs, 0);
        CHECK(snap.modules[2].used_by_len == 0);
    }
    da_snapshot_free(&snap);
}

static void test_parse_usb(void) {
    da_snapshot lsusb;
    memset(&lsusb, 0, sizeof lsusb);
    const char *lsusb_text =
        "Bus 001 Device 003: ID 1234:5678 ScopeBridge Lab Interface\n"
        "Bus 002 Device 004: ID 1d6b:0002\n"
        "not a device line\n";
    CHECK(da_parse_lsusb(lsusb_text, &lsusb) == 0);
    CHECK(lsusb.bindings_len == 2);
    if (lsusb.bindings_len == 2) {
        const da_driver_binding *b = &lsusb.bindings[0];
        CHECK_STR(b->object,
                  "Bus 001 Device 003: ID 1234:5678 ScopeBridge Lab Interface");
        CHECK_STR(b->bus, "usb");
        CHECK_STR(b->class_name, "usb");
        CHECK_STR(b->driver, "not reported");
        CHECK_STR(b->vendor_id, "1234");
        CHECK_STR(b->product_id, "5678");
        CHECK_STR(b->product_name, "ScopeBridge Lab Interface");
        CHECK(lsusb.bindings[1].product_name == NULL);
    }
    da_snapshot_free(&lsusb);

    da_snapshot proc;
    memset(&proc, 0, sizeof proc);
    const char *proc_text =
        "T:  Bus=01 Lev=01 Prnt=01 Port=00 Cnt=01 Dev#=  3 Spd=480 MxCh= 0\n"
        "D:  Ver= 2.00 Cls=00(>ifc ) Sub=00 Prot=00 MxPS=64 #Cfgs=  1\n"
        "P:  Vendor=0483 ProdID=5740 Rev= 2.00\n"
        "S:  Manufacturer=STMicroelectronics\n"
        "S:  Product=Virtual COM Port\n"
        "T:  Bus=02 Lev=01 Prnt=01 Port=01 Cnt=01 Dev#=  4 Spd=12 MxCh= 0\n"
        "P:  Vendor=1234 ProdID=abcd Rev= 1.00\n"
        "S:  Product=Second Device\n";
    CHECK(da_parse_usb_devices_proc(proc_text, &proc) == 0);
    CHECK(proc.bindings_len == 2);
    if (proc.bindings_len == 2) {
        CHECK_STR(proc.bindings[0].object, "Bus 01 Device 3");
        CHECK_STR(proc.bindings[0].vendor_id, "0483");
        CHECK_STR(proc.bindings[0].product_id, "5740");
        CHECK_STR(proc.bindings[0].product_name, "Virtual COM Port");
        CHECK_STR(proc.bindings[1].object, "Bus 02 Device 4");
        CHECK_STR(proc.bindings[1].vendor_id, "1234");
        CHECK_STR(proc.bindings[1].product_id, "abcd");
        CHECK_STR(proc.bindings[1].product_name, "Second Device");
    }
    da_snapshot_free(&proc);
}

static void test_parse_pci(void) {
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    const char *text =
        "0000:00:14.0 USB controller [0c03]: Intel Corporation Sunrise "
        "Point-LP USB 3.0 xHCI Controller [8086:9ded]\n"
        "\tKernel driver in use: xhci_hcd\n"
        "0000:00:1f.6 Ethernet controller [0200]: Intel Corporation Ethernet "
        "Connection I219-V [8086:1570]\n"
        "\tKernel driver in use: e1000e\n"
        "0000:01:00.0 VGA compatible controller [0300]: NVIDIA Corporation "
        "TU117M [10de:1f91]\n";
    CHECK(da_parse_lspci(text, &snap) == 0);
    CHECK(snap.bindings_len == 3);
    if (snap.bindings_len == 3) {
        const da_driver_binding *first = &snap.bindings[0];
        CHECK_STR(first->object, "0000:00:14.0");
        CHECK_STR(first->bus, "pci");
        CHECK_STR(first->class_name, "USB controller");
        CHECK_STR(first->driver, "xhci_hcd");
        CHECK_STR(first->vendor_id, "8086");
        CHECK_STR(first->product_id, "9ded");
        CHECK_STR(first->product_name,
                  "Intel Corporation Sunrise Point-LP USB 3.0 xHCI Controller");
        CHECK_STR(snap.bindings[1].driver, "e1000e");
        CHECK_STR(snap.bindings[2].driver, "unknown");
        CHECK_STR(snap.bindings[2].product_name, "NVIDIA Corporation TU117M");
    }

    char *vendor = NULL;
    char *product = NULL;
    CHECK(da_parse_lspci_ids(
              "USB controller [0c03] NVIDIA [10de:1f91] ignored [zzzz:1]",
              &vendor, &product) == 0);
    CHECK_STR(vendor, "10de");
    CHECK_STR(product, "1f91");
    free(vendor);
    free(product);
    da_snapshot_free(&snap);
}

static void test_parse_dmesg(void) {
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    const char *text =
        "[Mon Nov 28 10:12:00 2026] usb 1-1: driver failed to bind\n"
        "[Mon Nov 28 10:12:05 2026] usb 1-1: new device detected\n"
        "plain log line\n"
        "\n";
    CHECK(da_parse_dmesg(text, &snap) == 0);
    CHECK(snap.logs_len == 3);
    if (snap.logs_len == 3) {
        CHECK_STR(snap.logs[0].timestamp, "Mon Nov 28 10:12:00 2026");
        CHECK_STR(snap.logs[0].process, "kernel");
        CHECK_STR(snap.logs[0].subsystem, "kernel");
        CHECK_STR(snap.logs[0].category, "dmesg");
        CHECK_STR(snap.logs[0].message, "usb 1-1: driver failed to bind");
        CHECK_STR(snap.logs[2].timestamp, "");
        CHECK_STR(snap.logs[2].message, "plain log line");
    }
    da_snapshot_free(&snap);
}

static void test_graph_and_cycles(void) {
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    const char *modules =
        "Module Size Used by\n"
        "core 100 1 child\n"
        "child 50 0 -\n";
    CHECK(da_parse_modules(modules, &snap) == 0);
    CHECK(da_build_graph(&snap, &snap.graph) == 0);
    const da_graph_node *child = find_node(&snap.graph, "module:child");
    CHECK(child != NULL);
    CHECK_STR(node_attr(child, "size"), "50");
    CHECK_STR(node_attr(child, "refs"), "0");
    CHECK(has_edge(&snap.graph, "module:child", "module:core",
                   DA_EDGE_DEPENDS_ON));
    da_finding *findings = NULL;
    size_t findings_len = 0;
    CHECK(da_graph_findings(&snap.graph, &findings, &findings_len) == 0);
    CHECK(findings_len == 0);
    free_finding_array(findings, findings_len);
    da_snapshot_free(&snap);

    da_snapshot cyc;
    memset(&cyc, 0, sizeof cyc);
    const char *cycle =
        "Module Size Used by\n"
        "alpha 10 1 beta\n"
        "beta 20 1 gamma\n"
        "gamma 30 1 alpha\n";
    CHECK(da_parse_modules(cycle, &cyc) == 0);
    CHECK(da_build_graph(&cyc, &cyc.graph) == 0);
    findings = NULL;
    findings_len = 0;
    CHECK(da_graph_findings(&cyc.graph, &findings, &findings_len) == 0);
    CHECK(findings_len == 1);
    if (findings_len == 1) {
        CHECK_STR(findings[0].code, "module_cycle");
        CHECK(findings[0].severity == DA_SEV_ERROR);
        CHECK_STR(findings[0].target, "alpha,beta,gamma");
        CHECK_STR(findings[0].message,
                  "kernel module dependency cycle: alpha -> beta -> gamma");
    }
    free_finding_array(findings, findings_len);
    da_snapshot_free(&cyc);
}

static void test_files_backend(const char *bundle_dir,
                               const char *incomplete_dir) {
    char err[2048];
    err[0] = '\0';
    da_analyzer analyzer;
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    da_analyzer_files(&analyzer, bundle_dir, "fixture-host", DA_PLATFORM_LINUX);
    CHECK(da_analyzer_snapshot(&analyzer, &snap, err, sizeof err) == 0);
    da_analyzer_free(&analyzer);
    CHECK_STR(snap.host, "fixture-host");
    CHECK(snap.platform == DA_PLATFORM_LINUX);
    CHECK(snap.sources_len == 4);
    for (size_t i = 0; i < snap.sources_len; i++) {
        CHECK(snap.sources[i].ok);
    }
    if (snap.sources_len == 4) {
        CHECK_STR(snap.sources[0].name, "lsmod");
        CHECK_U64(snap.sources[0].records, 3);
        CHECK_STR(snap.sources[1].name, "lsusb");
        CHECK_U64(snap.sources[1].records, 2);
        CHECK_STR(snap.sources[2].name, "lspci");
        CHECK_U64(snap.sources[2].records, 3);
        CHECK_STR(snap.sources[3].name, "kernel_log");
        CHECK_U64(snap.sources[3].records, 2);
    }
    CHECK(snap.modules_len == 3);
    CHECK(snap.bindings_len == 5);
    CHECK(snap.logs_len == 2);
    CHECK_U64(count_finding_code(&snap, "source_unavailable"), 0);
    CHECK_U64(count_finding_code(&snap, "driver_log_error"), 1);
    CHECK_U64(count_finding_code(&snap, "driver_unbound"), 1);
    CHECK_U64(count_finding_code(&snap, "module_cycle"), 0);
    const da_graph_node *xhci = find_node(&snap.graph, "module:xhci_hcd");
    CHECK(xhci != NULL);
    CHECK_STR(node_attr(xhci, "size"), "278528");
    CHECK_STR(node_attr(xhci, "refs"), "0");
    const da_graph_node *usbcore = find_node(&snap.graph, "module:usbcore");
    CHECK(usbcore != NULL);
    CHECK_STR(node_attr(usbcore, "size"), "356352");
    CHECK(find_node(&snap.graph, "driver:xhci_hcd") != NULL);
    CHECK(find_node(&snap.graph, "driver:e1000e") != NULL);
    CHECK(find_node(&snap.graph, "kernel") != NULL);
    da_snapshot_free(&snap);

    memset(&snap, 0, sizeof snap);
    err[0] = '\0';
    da_analyzer_files(&analyzer, incomplete_dir, "partial-host",
                      DA_PLATFORM_LINUX);
    CHECK(da_analyzer_snapshot(&analyzer, &snap, err, sizeof err) == 0);
    da_analyzer_free(&analyzer);
    CHECK(snap.sources_len == 4);
    if (snap.sources_len == 4) {
        CHECK(snap.sources[0].ok);
        CHECK_U64(snap.sources[0].records, 1);
        CHECK(!snap.sources[1].ok);
        CHECK(!snap.sources[2].ok);
        CHECK(!snap.sources[3].ok);
        CHECK(snap.sources[1].error != NULL);
        CHECK(snap.sources[1].error && *snap.sources[1].error);
    }
    CHECK_U64(count_finding_code(&snap, "source_unavailable"), 3);
    CHECK(snap.modules_len == 1);
    da_snapshot_free(&snap);
}

static void check_u64_member(const da_value *object, const char *key,
                             uint64_t expected) {
    const da_value *value = da_v_obj_get(object, key);
    uint64_t actual = 0;
    CHECK(value != NULL);
    if (value) {
        CHECK(da_v_as_u64(value, &actual) == 0);
        CHECK_U64(actual, expected);
    }
}

static void check_array_len_member(const da_value *object, const char *key,
                                   size_t expected) {
    const da_value *value = da_v_obj_get(object, key);
    CHECK(value != NULL);
    if (value) {
        CHECK_U64(da_v_arr_len(value), expected);
    }
}

static void test_config_and_scenario(const char *scenario_path) {
    char err[2048];
    err[0] = '\0';
    da_lab_config cfg;
    CHECK(da_lab_config_default(&cfg, err, sizeof err) == 0);
    da_analyzer analyzer;
    memset(&analyzer, 0, sizeof analyzer);
    CHECK(da_analyzer_from_config(&cfg, "does-not-exist", &analyzer, err,
                                 sizeof err) != 0);
    CHECK(strstr(err, "unknown instrument") != NULL);

    da_scenario scenario;
    memset(&scenario, 0, sizeof scenario);
    CHECK(da_scenario_load(scenario_path, &scenario, err, sizeof err) == 0);
    CHECK_STR(scenario.name, "driver-stack-check");
    CHECK(scenario.len == 5);
    da_scenario_result result;
    CHECK(da_scenario_run(&cfg, &scenario, &result, err, sizeof err) == 0);
    CHECK(result.len == 5);
    static const char *const kinds[] = {
        "analyze_summary", "analyze_modules", "analyze_pci",
        "analyze_bindings", "analyze_logs"};
    for (size_t i = 0; i < result.len && i < 5; i++) {
        CHECK(result.steps[i].ok);
        CHECK_STR(result.steps[i].kind, kinds[i]);
    }
    CHECK_U64(result.logs.len, 10);
    if (result.len == 5) {
        check_array_len_member(result.steps[0].data, "modules", 3);
        check_array_len_member(result.steps[0].data, "bindings", 5);
        check_u64_member(result.steps[1].data, "count", 3);
        check_u64_member(result.steps[2].data, "count", 3);
        check_u64_member(result.steps[3].data, "count", 5);
        check_u64_member(result.steps[4].data, "count", 2);
        check_array_len_member(result.steps[4].data, "findings", 2);
    }
    da_value *value = da_scenario_result_to_value(&result);
    char *json = da_v_to_json(value, 1);
    CHECK(json != NULL);
    if (json) {
        da_value *round = da_v_parse_json(json, err, sizeof err);
        CHECK(round != NULL);
        if (round) {
            CHECK_STR(da_v_as_string(da_v_obj_get(round, "name")),
                      "driver-stack-check");
            const da_value *steps = da_v_obj_get(round, "steps");
            CHECK(steps != NULL);
            if (steps) {
                CHECK_U64(da_v_arr_len(steps), 5);
            }
            da_v_free(round);
        }
        free(json);
    }
    da_v_free(value);
    da_scenario_result_free(&result);
    da_scenario_free(&scenario);

    da_scenario bad;
    memset(&bad, 0, sizeof bad);
    err[0] = '\0';
    CHECK(da_scenario_parse("name: broken\nsteps:\n  - kind: nope\n"
                            "    instrument: mockanalyze\n",
                            &bad, err, sizeof err) != 0);
    CHECK(strstr(err, "unknown step kind") != NULL);
    da_lab_config_free(&cfg);
}

static void test_reports(void) {
    char err[2048];
    err[0] = '\0';
    da_analyzer analyzer;
    da_analyzer_mock(&analyzer, "mock-host", DA_PLATFORM_LINUX);
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    CHECK(da_analyzer_snapshot(&analyzer, &snap, err, sizeof err) == 0);
    da_analyzer_free(&analyzer);

    da_value *data = da_snapshot_to_value(&snap);
    da_value *envelope = da_envelope_ok("analyze demo", "mock-host", data, NULL);
    CHECK_STR(da_v_as_string(da_v_obj_get(envelope, "schema_version")),
              DA_SCHEMA_VERSION);

    char *csv = NULL;
    CHECK(da_csv_from_value(envelope, &csv, err, sizeof err) == 0);
    CHECK(csv != NULL);
    if (csv) {
        CHECK(strncmp(csv, "severity,code,target,message\n", 29) == 0);
        CHECK(strstr(csv, "driver_log_error") != NULL);
        CHECK(strstr(csv, "driver_unbound") != NULL);
        free(csv);
    }
    char *md = da_markdown_from_value(envelope, err, sizeof err);
    CHECK(md != NULL);
    if (md) {
        CHECK(strncmp(md, "# driveranalyzer report\n", 24) == 0);
        free(md);
    }
    da_v_free(envelope);

    da_value *payload = da_modules_payload(&snap);
    char *table = NULL;
    CHECK(da_csv_from_value(payload, &table, err, sizeof err) == 0);
    CHECK(table != NULL);
    if (table) {
        CHECK(strncmp(table, "name,refs,size,used_by\n", 23) == 0);
        CHECK(strstr(table, "usbcore") != NULL);
        free(table);
    }
    da_v_free(payload);

    da_finding finding;
    memset(&finding, 0, sizeof finding);
    finding.severity = DA_SEV_ERROR;
    finding.code = "driver_log_error";
    finding.target = "usb,1";
    finding.message = "bad \"x\"\nline";
    char *finding_csv = da_findings_csv(&finding, 1, err, sizeof err);
    CHECK(finding_csv != NULL);
    if (finding_csv) {
        CHECK(strstr(finding_csv, "\"usb,1\"") != NULL);
        CHECK(strstr(finding_csv, "\"bad \"\"x\"\"\nline\"") != NULL);
        free(finding_csv);
    }
    err[0] = '\0';
    CHECK(da_findings_csv(&finding, 0, err, sizeof err) == NULL);
    CHECK(strstr(err, "no findings") != NULL);

    err[0] = '\0';
    CHECK(da_v_parse_json("{broken", err, sizeof err) == NULL);
    CHECK(strstr(err, "json:") != NULL);
    da_snapshot_free(&snap);
}

static void test_event_queue_and_native_replay(void) {
    char err[2048];
    err[0] = '\0';
    char path[] = "/tmp/kernelscope-test-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) {
        return;
    }
    close(fd);

    const unsigned char blob[] = {1, 2, 3};
    da_queue q;
    da_queue_init(&q);
    const int64_t log_ts = 1700000000LL * 1000000000LL;
    CHECK(da_queue_push(&q, DA_EV_MODULE, DA_SRC_PROC, 1000000000LL, 1, 42,
                        4096, 2, 0, "usbcore", "xhci_hcd", NULL, NULL, NULL,
                        NULL, NULL, NULL, blob, sizeof blob) == 0);
    CHECK(da_queue_push(&q, DA_EV_USB_DEVICE, DA_SRC_SYSFS_USB, 2000000000LL,
                        1, 43, 1, 3, 0, "Bus 001 Device 003", "usb", "usbhid",
                        "1234", "5678", "Lab Widget", NULL, NULL, NULL, 0) == 0);
    CHECK(da_queue_push(&q, DA_EV_PCI_DEVICE, DA_SRC_SYSFS_PCI, 3000000000LL,
                        1, 44, 0, 28, 0, "0000:00:14.0", "pci", "xhci_hcd",
                        "8086", "9ded", "USB controller", "0c03", NULL, NULL,
                        0) == 0);
    CHECK(da_queue_push(&q, DA_EV_KERNEL_LOG, DA_SRC_KMSG, log_ts, 1, 45, 3,
                        99, 0, "usb 1-1: timeout waiting for device", "usb",
                        "kmsg", "kernel", NULL, NULL, NULL, NULL, NULL, 0) == 0);
    CHECK(da_queue_dump(&q, path) == 0);

    da_queue loaded;
    da_queue_init(&loaded);
    CHECK(da_queue_load(&loaded, path) == 0);
    CHECK(loaded.len == 4);
    if (loaded.len == 4) {
        CHECK(loaded.items[0].kind == DA_EV_MODULE);
        CHECK_U64(loaded.items[0].n[0], 4096);
        CHECK_STR(loaded.items[0].s[0], "usbcore");
        CHECK_STR(loaded.items[2].s[5], "USB controller");
        CHECK_U64(loaded.items[0].blob_len, sizeof blob);
    }
    da_queue_free(&loaded);

    da_options options;
    memset(&options, 0, sizeof options);
    options.abi_version = DA_ABI_VERSION;
    options.replay_path = path;
    da_ctx *ctx = da_open(&options);
    CHECK(ctx != NULL);
    if (ctx) {
        da_event event;
        int rc = da_next(ctx, &event);
        CHECK(rc == DA_OK);
        CHECK(event.kind == DA_EV_MODULE);
        CHECK_U64(event.n0, 4096);
        CHECK(event.s[0].len == strlen("usbcore"));
        CHECK(strncmp(event.s[0].ptr, "usbcore", event.s[0].len) == 0);
        CHECK_U64(event.blob_len, sizeof blob);
        size_t count = 1;
        while ((rc = da_next(ctx, &event)) == DA_OK) {
            count++;
        }
        CHECK(rc == DA_EOF);
        CHECK_U64(count, 4);
        da_close(ctx);
    }

    da_analyzer analyzer;
    CHECK(da_analyzer_native(&analyzer, "1h", "native-host", path, NULL, err,
                             sizeof err) == 0);
    da_snapshot snap;
    memset(&snap, 0, sizeof snap);
    CHECK(da_analyzer_snapshot(&analyzer, &snap, err, sizeof err) == 0);
    da_analyzer_free(&analyzer);
    CHECK(snap.sources_len == 4);
    for (size_t i = 0; i < snap.sources_len; i++) {
        CHECK(snap.sources[i].ok);
    }
    CHECK(snap.modules_len == 1);
    if (snap.modules_len == 1) {
        CHECK_STR(snap.modules[0].name, "usbcore");
        CHECK_U64(snap.modules[0].size, 4096);
        CHECK_U64(snap.modules[0].refs, 2);
        CHECK(snap.modules[0].used_by_len == 1);
        if (snap.modules[0].used_by_len == 1) {
            CHECK_STR(snap.modules[0].used_by[0], "xhci_hcd");
        }
    }
    CHECK(snap.bindings_len == 2);
    if (snap.bindings_len == 2) {
        CHECK_STR(snap.bindings[0].bus, "usb");
        CHECK_STR(snap.bindings[0].driver, "usbhid");
        CHECK_STR(snap.bindings[0].product_name, "Lab Widget");
        CHECK_STR(snap.bindings[1].bus, "pci");
        CHECK_STR(snap.bindings[1].class_name, "USB controller");
        CHECK_STR(snap.bindings[1].driver, "xhci_hcd");
    }
    CHECK(snap.logs_len == 1);
    if (snap.logs_len == 1) {
        char timestamp[64];
        da_format_utc(log_ts, timestamp, sizeof timestamp);
        CHECK_STR(snap.logs[0].timestamp, timestamp);
        CHECK_STR(snap.logs[0].timestamp, "2023-11-14T22:13:20Z");
        CHECK_STR(snap.logs[0].process, "kernel");
        CHECK_STR(snap.logs[0].subsystem, "usb");
        CHECK_STR(snap.logs[0].category, "kmsg");
        CHECK_STR(snap.logs[0].message,
                  "usb 1-1: timeout waiting for device");
    }
    CHECK_U64(count_finding_code(&snap, "driver_log_error"), 1);
    CHECK_U64(count_finding_code(&snap, "driver_unbound"), 0);
    CHECK_U64(count_finding_code(&snap, "source_unavailable"), 0);
    da_snapshot_free(&snap);
    da_queue_free(&q);
    unlink(path);

    char error_path[] = "/tmp/kernelscope-error-XXXXXX";
    fd = mkstemp(error_path);
    CHECK(fd >= 0);
    if (fd < 0) {
        return;
    }
    close(fd);
    da_queue errors;
    da_queue_init(&errors);
    CHECK(da_queue_push(&errors, DA_EV_SOURCE_ERROR, DA_SRC_KMSG, 5000000000LL,
                        0, 0, 0, 0, 0, "kernel_log", "permission denied", NULL,
                        NULL, NULL, NULL, NULL, NULL, NULL, 0) == 0);
    CHECK(da_queue_dump(&errors, error_path) == 0);
    da_queue_free(&errors);

    err[0] = '\0';
    CHECK(da_analyzer_native(&analyzer, "1h", "error-host", error_path, NULL,
                             err, sizeof err) == 0);
    memset(&snap, 0, sizeof snap);
    CHECK(da_analyzer_snapshot(&analyzer, &snap, err, sizeof err) == 0);
    da_analyzer_free(&analyzer);
    CHECK(snap.sources_len == 4);
    if (snap.sources_len == 4) {
        CHECK(snap.sources[3].name && strcmp(snap.sources[3].name,
                                             "kernel_log") == 0);
        CHECK(!snap.sources[3].ok);
        CHECK(snap.sources[3].error != NULL);
        if (snap.sources[3].error) {
            CHECK(strstr(snap.sources[3].error, "permission denied") != NULL);
        }
    }
    CHECK_U64(count_finding_code(&snap, "source_unavailable"), 1);
    da_snapshot_free(&snap);
    unlink(error_path);

    da_queue bad;
    da_queue_init(&bad);
    CHECK(da_queue_load(&bad, "/nonexistent/kernelscope-dump.bin") == -1);
    da_queue_free(&bad);
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr,
                "usage: %s <bundle-dir> <incomplete-dir> <scenario.yaml>\n",
                argv[0]);
        return 2;
    }
    test_parse_modules();
    test_parse_usb();
    test_parse_pci();
    test_parse_dmesg();
    test_graph_and_cycles();
    test_files_backend(argv[1], argv[2]);
    test_config_and_scenario(argv[3]);
    test_reports();
    test_event_queue_and_native_replay();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all kernelscope tests passed\n");
    return 0;
}
