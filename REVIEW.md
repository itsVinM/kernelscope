# Review notes: analyzer-only rewrite

## What changed

- Removed the oscilloscope backend, SCPI dialect table, fake scope, waveform CSV, and the low-level debug adapter entirely.
- Renamed the crate/binary to `driveranalyzer`; the GitHub repository keeps its historical name `scopedriver`.
- Replaced `MacAnalyzer` with `DriverAnalyzer` and a `Platform` enum: `MacOS`, `Linux`, `Container`.
- Added Linux local sources (`lsmod`, `lsusb`, `dmesg -T`) and container sources via `docker exec`.
- Added mock and evidence-bundle sources for every platform; bundle file names are `kextstat.txt`, `ioreg.txt`, `unified_log.json`, `modules.txt`, `lsusb.txt`, `dmesg.txt`.
- Typed evidence model: `SourceStatus`, `KextInfo`, `ModuleInfo`, `DriverBinding`, `LogRecord`, `Finding`.
- Added `CORE_CODE_ANALYSIS.md` with the module map, data flow, contracts, and extension points.

## Contracts

JSON envelope fields: `schema_version`, `command`, `target`, `status`, `timestamp`, `logs`, `data`. Schema is `driveranalyzer/1` for success and error envelopes.

Analyzer snapshot fields: `host`, `platform`, `collected_at`, `window`, `sources`, `kexts`, `modules`, `bindings`, `logs`, `findings`.

Collector commands:

- macOS: `kextstat -kl`, `ioreg -p IOUSB -l -w0`, `log show --style json --last <window> --predicate ...`
- Linux: `lsmod`, `lsusb`, `dmesg -T`
- Container: `docker exec <name> cat /proc/modules`, `docker exec <name> cat /proc/bus/usb/devices`, `docker exec <name> dmesg -T`

Window validation accepts `<digits><m|h|d>` only. Failed sources become `source_unavailable` warnings; matching log messages become `driver_log_error`; bindings with `driver == "unknown"` become `driver_unbound`.

CSV export extracts `findings` from the envelope or scenario steps; if there are none it renders the first non-empty record array (`kexts`, `modules`, `bindings`, `logs`, `sources`, `steps`) as a table.

## Verification

```sh
cargo check --all-targets
cargo test --all-targets              # 20 tests
cargo clippy --all-targets -- -D warnings
driveranalyzer devices
driveranalyzer analyze sources --platform linux
driveranalyzer analyze demo --platform linux --format csv
driveranalyzer analyze files bundle --platform linux --format csv
driveranalyzer run examples/analyze.yaml --format csv
driveranalyzer report run.json --format csv
```

## Boundary with Python

Python stays orchestration/reporting. This crate is the native collection and parsing backend, with a stable JSON contract for Python consumers.
