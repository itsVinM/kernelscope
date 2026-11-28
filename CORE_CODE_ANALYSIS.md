# Core code analysis: `driveranalyzer`

This document explains the implementation in the repository historically named `scopedriver`. The crate and binary are now `driveranalyzer`; the oscilloscope and low-level debug backends were removed. This is an architecture and reasoning guide, not a generated source listing.

## 1. What the tool is

`driveranalyzer` turns host evidence into a typed snapshot and a small set of findings:

```text
CLI / YAML scenario
        |
        v
  DriverAnalyzer  ---- validates platform + window
        |
        v
  DriverSource (dyn) ---- kextstat / ioreg / log show
        |                  lsmod / lsusb / dmesg -T
        |                  docker exec ...
        |                  bundled fixture / saved files
        v
  parser per source ----> KextInfo | ModuleInfo | DriverBinding | LogRecord
        |
        v
  finding rules ----> source_unavailable | driver_log_error | driver_unbound
        |
        v
  DriverSnapshot ----> Envelope<Value> ----> JSON | YAML | CSV | Markdown
```

It is a **diagnostic analyzer**, not an instrument controller. It observes driver state and reports evidence; it does not actuate or repair anything.

**Scope boundary:** this repo deliberately stays host-level (macOS, Linux, containers). A PCIe / Rocky Linux analyzer with hardware-specific evidence is a separate work-side successor; the reusable asset here is the CLI and JSON contract, not PCIe details.

## 2. Module map

| File | Responsibility |
|---|---|
| `src/main.rs` | clap CLI, platform/format parsing, envelope emission, CSV fallback, report conversion |
| `src/lib.rs` | Public library surface; re-exports engine types |
| `src/engine/analyze.rs` | Core domain: `Platform`, `SourceKey`, source trait + four implementations, parsers, finding rules, `DriverAnalyzer` |
| `src/engine/config.rs` | YAML `LabConfig` with tagged `InstrumentConfig` variants and a default config |
| `src/engine/scenario.rs` | YAML `Scenario`, `Step` enum, synchronous `LabRunner`, per-step failure isolation |
| `src/engine/report.rs` | `Envelope<T>`, JSON/YAML serialization, findings CSV, Markdown wrapper, file writer |
| `src/engine/log.rs` | Shared `LogEvent` struct used by envelopes and the runner |
| `src/engine/error.rs` | Single `LabError` enum with `thiserror` messages |
| `examples/lab.yaml` | Config example: macOS, Linux, container, bundle, mock |
| `examples/analyze.yaml` | Scenario example using the mock instrument |
| `Dockerfile`, `compose.yaml` | Reproducible Linux runtime and optional container-target analysis |

## 3. The central abstraction: `DriverSource`

Everything interesting starts with a two-method trait:

```rust
pub trait DriverSource: Send + std::fmt::Debug {
    fn host(&self) -> &str;
    fn run(&self, key: SourceKey, window: &str) -> Result<String, LabError>;
}
```

A source returns **raw text**; it knows nothing about typed records or findings. That split is deliberate: collection, parsing, and interpretation are separate stages.

Four implementations cover every environment you actually have:

| Implementation | Where it runs | Backed by |
|---|---|---|
| `MacSource` | Local macOS | `Command::new` spawning `kextstat`, `ioreg`, `log show` |
| `LinuxSource` | Local Linux | `lsmod`, `lsusb`, `dmesg -T` |
| `ContainerSource` | Docker host | `docker exec <name> cat /proc/modules`, `cat /proc/bus/usb/devices`, `dmesg -T` |
| `FileSource` | Anywhere | Files in a bundle directory: `kextstat.txt`, `ioreg.txt`, `unified_log.json`, `modules.txt`, `lsusb.txt`, `dmesg.txt` |
| `MockSource` | Anywhere | Constant fixture strings compiled into the crate |

`execute()` is the single shell boundary: it checks exit status and converts stdout with `String::from_utf8_lossy`, so a missing binary is an error rather than a panic. Because `DriverSource` is a trait object, the rest of the code does not care whether evidence came from a real host, a container, or a replayed file.

`Platform` selects which three `SourceKey`s are collected:

- `MacOS` → `Kexts`, `IoRegistry`, `UnifiedLog`
- `Linux` / `Container` → `Modules`, `UsbDevices`, `KernelLog`

`SourceKey::command()` also centralizes command display, including the `docker exec` prefix. This is what `analyze sources` prints — it documents the collector contract without running anything.

## 4. `DriverAnalyzer::snapshot()` — the pipeline

`snapshot()` is the heart of the implementation:

1. Pick source keys from `self.platform`.
2. For each key, build a display command and call `self.source.run(key, window)`.
3. On success, dispatch to the right parser, store typed records, and push a `SourceStatus { ok: true, records, .. }`.
4. On failure, push `SourceStatus { ok: false, error: Some(..) }` and **continue**. One missing collector does not abort the analysis.
5. Derive findings from the accumulated evidence.
6. Return `DriverSnapshot` with `host`, `platform`, `collected_at`, `window`, `sources`, `kexts`, `modules`, `bindings`, `logs`, `findings`.

That per-source error isolation is the most important test-engineering property in the code: partial evidence is still useful, and the failure itself becomes evidence (`source_unavailable`).

### Window validation

`validate_window()` accepts only `<digits><m|h|d>`, e.g. `1h`, `24h`, `30m`. It rejects non-ASCII and malformed input before any process is spawned. The mock and file sources ignore the window because their evidence is already captured; local log collection uses it in `log show --last <window>`.

## 5. Parsers and the evidence model

All parsers are small, pure functions over `&str`, which is why they are easy to unit test with fixtures.

| Parser | Input shape | Output |
|---|---|---|
| `parse_kextstat` | `kextstat -kl` table; skips header; reads index, refs, name, version, `<Linked Against>` | `KextInfo` |
| `parse_ioreg` | Indented `+-o` / `|-o` object headers plus `"key" = value` properties | Intermediate `IoObject`, then `DriverBinding` |
| `parse_unified_log` | JSON array *or* newline-delimited JSON objects | `LogRecord` from `eventMessage`, `timestamp`, `process`, `subsystem`, `category` |
| `parse_modules` | `lsmod` table; filters header, `-`, `Live`, and hex offsets | `ModuleInfo` |
| `bindings_from_lsusb` | `Bus ... ID vendor:product Name` lines | `DriverBinding` with `class = "usb"` and `driver = "not reported"` |
| `parse_dmesg` | `[timestamp] message` lines (or bare lines) | `LogRecord` with `process`/`subsystem` = `kernel` |

`bindings_from_ioreg()` maps `IOClass` to `driver`, and reads `idVendor`, `idProduct`, and `USB Product Name` into optional fields. A missing `IOClass` becomes `"unknown"`, which feeds a finding.

**Bug fixed during this analysis:** `parse_kextstat` originally sliced `t[8..]` after guarding only `t.len() < 7`, so a short row could panic. The guard is now `t.len() < 9`, with a regression test. Parsers should discard malformed rows, never take down a collection run.

## 6. Finding rules

There are three deliberate, explainable rules:

| Code | Severity | Trigger |
|---|---|---|
| `source_unavailable` | Warning | A `SourceStatus` has `ok == false`; message is the underlying error |
| `driver_log_error` | Error | A log message contains `failed`, `error`, `timeout`, `disconnect`, or `panic` (case-insensitive) |
| `driver_unbound` | Warning | A `DriverBinding` has `driver == "unknown"` |

They are intentionally simple: deterministic, cheap, and easy for a reviewer to verify against raw evidence. The rule engine is the place to add domain-specific QRNG/hardware checks later without changing collectors or output contracts.

## 7. Config and scenario runner

`InstrumentConfig` is a serde-tagged enum:

```rust
enum InstrumentConfig {
    Analyze { platform, window, host, container },
    MockAnalyze { host },
    AnalyzeFiles { dir, platform, host },
}
```

Both `main.rs::analyzer_handle()` and `scenario.rs::LabRunner::analyzer()` translate config into a `DriverAnalyzer`. The duplication is small; keeping it explicit avoids a hidden global registry.

`LabRunner::run()` walks `Vec<Step>` synchronously. Each step calls the analyzer, converts its view (`summary`, `kexts`, `modules`, `bindings`, `logs`) into JSON, and records `ok`/`error` per step. A failed step is recorded and the scenario continues — the same isolation principle as per-source collection. The runner is intentionally **not async**: there is no network protocol or concurrent instrument traffic here, so removing `tokio` removed a dependency without losing behavior.

## 8. Output contracts

Every command emits the same envelope:

```json
{
  "schema_version": "driveranalyzer/1",
  "command": "analyze demo",
  "target": "mock-host",
  "status": "ok",
  "timestamp": 1795866125,
  "logs": [],
  "data": {}
}
```

- `logs` carries up to 20 `LogEvent`s derived from findings (`error` → `error`, `warning` → `warn`).
- `report.rs` provides `findings_csv()` for `severity,code,target,message`.
- `main.rs::envelope_csv()` first tries findings; if none exist, it renders the first non-empty record array (`kexts`, `modules`, `bindings`, `logs`, `sources`, `steps`) as a generic CSV table. This is why `analyze modules --format csv` works without special-case code.
- Errors always print an error envelope and exit non-zero, so machine consumers never have to parse human text.

## 9. Testing strategy

20 tests, no hardware required:

- **Parser tests** against realistic fixture strings for kextstat, IORegistry, unified log, `lsmod`, `lsusb`, and `dmesg`.
- **Rule tests** for error-message matching and invalid windows.
- **Pipeline tests**: `mock_snapshot_collects_all_sources`, `mock_linux_snapshot_uses_linux_sources`, `container_commands_use_docker_exec`, `reads_evidence_bundle`.
- **Regression test** for short `kextstat` rows.
- **Scenario tests** for YAML parsing and multi-step mock execution.
- **CLI parse tests** in `main.rs` for `analyze summary --format csv` and `analyze container <name> --window 24h`.
- **Contract tests** for envelope schema and CSV escaping.

The pattern is: test parsers with strings, test orchestration with `MockSource`, test real host commands manually and via evidence bundles. That keeps CI deterministic even when `ioreg` or `dmesg` is unavailable or sandboxed.

## 10. Packaging

`Dockerfile` uses a Rust builder stage and a slim Debian runtime with `kmod` and `usbutils`. `compose.yaml` provides:

- `analyzer`: replay bundles and run scenarios with `./bundle` mounted read-only.
- `container-target` (profile `container`): mounts the Docker socket and host CLI so `docker exec` works from inside the analyzer container.

This makes the Linux/container story reproducible rather than dependent on whatever is installed on a given workstation.

## 11. Design decisions and tradeoffs

| Decision | Why | Tradeoff |
|---|---|---|
| Analyzer-only | Matches hosts you can actually analyze; no scope or PCIe hardware needed | Loses the async SCPI/binary-waveform proof point (still in git history and `protocol_auditor_stm32`) |
| Crate renamed, repo kept | Honest binary name, open PR URL and history preserved | `scopedriver` repo name needs a one-line explanation |
| Trait-object sources | One pipeline for local, container, mock, and replay | Slight dynamic dispatch cost, irrelevant next to process spawning |
| Sync scenario runner | No concurrent protocol traffic | Not a model for high-throughput instrument polling |
| Simple keyword findings | Deterministic and reviewable | Not a full diagnosis engine; deliberately narrow |
| JSON first, CSV/Markdown derived | Stable machine contract for Python orchestration | CSV is a view, not a second source of truth |

## 12. Extension points

1. **New platform**: add a `Platform` variant, a `DriverSource` impl, source keys, and parser dispatch. CLI needs one clap variant.
2. **New finding rule**: add a pure function in `snapshot()` that reads typed records and appends a `Finding`. No collector changes.
3. **New report consumer**: read `driveranalyzer/1` JSON from Python; typed orchestration stays in Python, collection stays here.
4. **QRNG domain checks**: feed device-tree/USB findings into a Python characterization manifest and correlate with NIST test batches.
5. **Container depth**: extend beyond `/proc` and `dmesg` to cgroup and namespace evidence for sandbox-related experiments, if that work resumes.

## 13. Limitations

- Collection depends on host tools and permissions (`dmesg` often needs privileges; `ioreg` may be blocked inside restricted sandboxes). Evidence-bundle replay is the mitigation.
- `driver_log_error` is keyword-based; it is a triage signal, not root-cause attribution.
- The tool does not remediate or configure drivers.
- Container analysis assumes a reachable Docker daemon and a running target container.
- The public schema changed from `scopedriver/1` to `driveranalyzer/1`; consumers must be updated.

## 14. How to explain it in an interview

> I built a typed driver-analysis CLI for macOS, Linux, and containers. It collects kernel-extension, module, USB-binding, and driver-log evidence through a single source abstraction, replays saved bundles for offline analysis, and reduces noisy host output into structured findings with stable JSON and CSV contracts. The design isolates failures per source, keeps parsers pure and unit-tested, and leaves orchestration to Python. It came out of replacing an oscilloscope-driver experiment with a tool I could actually exercise on my own systems.

Keep the claim at that level: reproducible evidence and traceability are the asset; the specific shell commands are implementation detail.
