# Review notes: lab backend vertical slice

## What changed

- Kept the low-level SCPI/TCP client and the fake scope.
- Restored the YAML dialect table as `DialectTable`.
- Added a low-level debug backend: `MockDebugTarget`, `DebugClient`, `DebugHandle`.
- Added shared layers: `LabConfig`, `Envelope<T>`, `LogEvent`, `Scenario`, `LabRunner`, CSV/Markdown reports.
- Replaced the old CLI with `devices`, `scope`, `debug`, `run`, and `report`.

## Contracts

JSON envelope fields: `schema_version`, `command`, `target`, `status`, `timestamp`, `logs`, `data`.

Debug probe wire: newline-delimited JSON. Ops: `status`, `read32`, `write32`, `step`, `halt`, `resume`.

## Verification

```sh
cargo check --all-targets
cargo test --all-targets
cargo clippy --all-targets -- -D warnings
scopedriver scope brands
scopedriver debug status
scopedriver debug read32 0x80000000
scopedriver run examples/capture.yaml --out run.json
scopedriver report run.json --format md --out run.md
```

## Boundary with Python

Python stays orchestration/reporting. This crate is the native low-level backend.
