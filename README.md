# scopedriver

A Rust lab backend with two composable backends behind one JSON CLI:

- **`scope`** — multi-brand SCPI oscilloscope driver with a YAML dialect table and in-process fake instrument.
- **`debug`** — low-level NEORV/PCIe-style debug adapter. Real targets speak newline-delimited JSON over TCP; `mockdebug` is in-memory.

Shared layers: YAML device config, typed JSON envelope, structured logs, scenario runner, JSON/YAML/CSV reports.

## Build and test

```sh
cargo build --release
cargo test --all-targets
cargo clippy --all-targets -- -D warnings
```

## CLI

```sh
scopedriver devices
scopedriver scope brands
scopedriver scope brand-info RIGOL
scopedriver scope detect 192.168.1.15
scopedriver scope query RIGOL 192.168.1.15 "*IDN?"
scopedriver scope capture RIGOL 192.168.1.15 --channels 1 2
scopedriver scope demo --frames 5

scopedriver debug protocol
scopedriver debug status
scopedriver debug read32 0x80000000
scopedriver debug write32 0x80000000 0x1
scopedriver debug step 4
scopedriver debug halt
scopedriver debug resume
```

## Scenario

```sh
scopedriver run examples/capture.yaml --out run.json
scopedriver report run.json --format md --out run.md
```

## Debug probe wire contract

Request:

```json
{"op":"read32","addr":2147483648}
```

Response:

```json
{"ok":true,"data":3735928559}
```

Ops: `status`, `read32`, `write32`, `step`, `halt`, `resume`.

## Design note

Python remains the orchestration/reporting layer. This crate is the native backend for safe/fast low-level I/O.
