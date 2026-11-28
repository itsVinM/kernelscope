# driveranalyzer

A focused driver-stack analyzer for the machine you actually use: **macOS**, **Linux**, and **containers**. It turns host evidence — loaded extensions/modules, device bindings, and driver logs — into a typed snapshot and a short list of findings.

The repository, crate, and binary are all named `driveranalyzer`. The repository was renamed from its earlier instrument-driver name `scopedriver`; GitHub redirects the old URL. The oscilloscope and debug backends were removed.

## What it does

- Collects from local macOS (`kextstat`, `ioreg`, unified log), local Linux (`lsmod`, `lsusb`, `dmesg -T`), or a named container via `docker exec`.
- Replays saved evidence bundles so a failure can be analyzed offline.
- Uses an in-process mock fixture for hardware-free demos and CI.
- Emits one typed JSON envelope with structured logs, plus YAML/CSV views.
- Runs YAML scenarios and converts reports to Markdown or CSV.

Shared layers: YAML config, typed JSON envelope, structured logs, scenario runner, JSON/YAML/CSV reports. See [CORE_CODE_ANALYSIS.md](CORE_CODE_ANALYSIS.md) for the architecture walkthrough.

## Build and test

```sh
cargo build --release
cargo test --all-targets
cargo clippy --all-targets -- -D warnings
```

## CLI

```sh
driveranalyzer devices --config examples/lab.yaml

driveranalyzer analyze sources --platform macos
driveranalyzer analyze sources --platform linux
driveranalyzer analyze sources --platform container --container lab-runner

driveranalyzer analyze macos --window 1h --host macbook
driveranalyzer analyze linux --window 24h --host lab-host
driveranalyzer analyze container lab-runner --window 1h
driveranalyzer analyze files ./bundle --platform linux --host lab-host
driveranalyzer analyze demo --platform linux --format csv

driveranalyzer analyze summary --instrument mockanalyze
driveranalyzer analyze modules --instrument linux --config examples/lab.yaml
driveranalyzer analyze bindings --instrument mockanalyze --format csv
driveranalyzer analyze logs --instrument mockanalyze
```

`--window` accepts a number followed by `m`, `h`, or `d` (for example `1h`, `24h`). Invalid windows are rejected before any command runs.

## Sources

| Platform | Source | Command | Parsed into |
|---|---|---|---|
| macOS | `kexts` | `kextstat -kl` | `KextInfo` |
| macOS | `ioreg` | `ioreg -p IOUSB -l -w0` | `DriverBinding` |
| macOS | `unified_log` | `log show --style json --last <window> --predicate ...` | `LogRecord` |
| Linux | `lsmod` | `lsmod` | `ModuleInfo` |
| Linux | `lsusb` | `lsusb` | `DriverBinding` |
| Linux | `kernel_log` | `dmesg -T` | `LogRecord` |
| Container | `lsmod` | `docker exec <name> cat /proc/modules` | `ModuleInfo` |
| Container | `lsusb` | `docker exec <name> cat /proc/bus/usb/devices` | `DriverBinding` |
| Container | `kernel_log` | `docker exec <name> dmesg -T` | `LogRecord` |

Snapshot fields: `host`, `platform`, `collected_at`, `window`, `sources`, `kexts`, `modules`, `bindings`, `logs`, `findings`.

Finding codes: `source_unavailable`, `driver_log_error`, `driver_unbound`. CSV export writes `severity,code,target,message`; views without findings (such as `kexts` or `modules`) fall back to a generic record table.

## Evidence bundles

`analyze files <dir>` replays previously captured output. Save what a host produced and re-analyze it anywhere:

```sh
mkdir -p bundle
# macOS
kextstat -kl > bundle/kextstat.txt
ioreg -p IOUSB -l -w0 > bundle/ioreg.txt
/usr/bin/log show --style json --last 1h --predicate 'eventMessage CONTAINS[c] "driver"' > bundle/unified_log.json
# Linux (or from a container with /proc mounted)
lsmod > bundle/modules.txt
lsusb > bundle/lsusb.txt
dmesg -T > bundle/dmesg.txt

driveranalyzer analyze files bundle --platform linux --host lab-host --out snapshot.json
```

`mockanalyze` uses the bundled fixture and needs no host. `analyze` reads the local machine.

## Docker

```sh
docker compose build
docker compose run --rm analyzer analyze files bundle --platform linux --host lab-host --format csv
docker compose --profile container run --rm container-target analyze container lab-runner
```

The `container-target` service mounts the host Docker socket and CLI so `docker exec` works inside the analyzer container.

## Scenario and reports

```sh
driveranalyzer run examples/analyze.yaml --out run.json
driveranalyzer report run.json --format md --out run.md
driveranalyzer report run.json --format csv --out findings.csv
```

## Design note

Python remains the orchestration/reporting layer for characterization campaigns. This crate is the native, typed collection and parsing backend: safe/fast low-level evidence work with a stable JSON contract that Python can consume.
