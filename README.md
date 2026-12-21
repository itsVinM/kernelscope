# KernelScope

KernelScope is a C-based Linux driver-stack analyzer. It collects modules,
USB and PCI devices, and kernel logs, correlates them into a typed graph, and
produces findings in JSON, YAML, CSV, or Markdown.

## Features

- Native Linux collectors using `/proc`, sysfs, `/dev/kmsg`, and netlink
- Container collection through `docker exec`
- Replayable evidence bundles and native event dumps
- Typed module, device, and driver graph
- Configurable YAML scenarios
- Multiple report formats

## Repository layout

```text
include/          Public C APIs and data types
src/              Collector, engine, parsers, CLI, and reporters
container/       Container runtime image
examples/        Sample lab configuration and scenario
compose.yaml     Local container entry points
Makefile         Native build and smoke tests
```

## Requirements

- C11 compiler
- `make`
- `pkg-config`
- `libyaml`
- Linux tools for shell-based collection: `lsmod`, `lsusb`, `lspci`, `dmesg`

## Build

```sh
make
make test
./build/driveranalyzer --help
```

Clean build artifacts:

```sh
make clean
```

## Quick start

Run the built-in demo:

```sh
./build/driveranalyzer analyze demo --format json
```

Collect with shell tools:

```sh
./build/driveranalyzer analyze linux --window 1h --host lab-host
```

Collect directly through the native C collectors:

```sh
./build/driveranalyzer analyze linux --native --window 1h --host lab-host
```

Capture native events for replay on another machine:

```sh
./build/driveranalyzer analyze linux --native --dump events.bin \
  --out snapshot.json
./build/driveranalyzer analyze linux --replay events.bin --host lab-host
```

## Collection sources

| Source | Shell-based collector | Native collector |
|---|---|---|
| Modules | `lsmod` | `/proc/modules` |
| USB devices | `lsusb` | `/sys/bus/usb/devices` |
| PCI devices | `lspci -Dnnk` | `/sys/bus/pci/devices` |
| Kernel log | `dmesg -T` | `/dev/kmsg` |
| Container | `docker exec` | Not applicable |

Native access may require elevated privileges. If a collector is unavailable,
the snapshot includes a `source_unavailable` finding instead of failing the
entire analysis.

## Evidence bundles

Replay captured command output from a directory:

```sh
mkdir -p bundle
lsmod > bundle/modules.txt
lsusb > bundle/lsusb.txt
lspci -Dnnk > bundle/lspci.txt
dmesg -T > bundle/dmesg.txt

./build/driveranalyzer analyze files bundle \
  --platform linux --host lab-host --out snapshot.json
```

Native dumps use the separate `DADUMP01` binary format and preserve
collector-error events across replay.

## Scenarios and reports

Run a scenario:

```sh
./build/driveranalyzer run examples/analyze.yaml --out run.json
```

Convert a snapshot or scenario result:

```sh
./build/driveranalyzer report run.json --format md --out run.md
./build/driveranalyzer report run.json --format csv --out findings.csv
```

## Docker

Build and run the analyzer:

```sh
docker compose build
docker compose run --rm analyzer analyze linux --native --host localhost
docker compose run --rm analyzer analyze demo --format csv
```

To analyze a running container, enable the container profile:

```sh
docker compose --profile container run --rm container-target \
  analyze container lab-runner
```

The container-target service mounts the host Docker socket and CLI.

## Output

Snapshot schema: `driveranalyzer/2`

Top-level fields:

- `host`
- `platform`
- `collected_at`
- `window`
- `sources`
- `modules`
- `bindings`
- `logs`
- `findings`
- `graph`

Finding codes:

| Code | Severity | Meaning |
|---|---|---|
| `source_unavailable` | Warning | One collector could not run |
| `driver_log_error` | Error | A kernel log contains an error pattern |
| `driver_unbound` | Warning | A PCI or USB device has no driver |
| `module_cycle` | Error | The module dependency graph contains a cycle |
