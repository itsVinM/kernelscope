# KernelScope

[![CI](https://github.com/itsVinM/kernelscope/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/itsVinM/kernelscope/actions/workflows/ci.yml)
![C11](https://img.shields.io/badge/C-11-00599C?style=flat&logo=c&logoColor=white)
![Linux](https://img.shields.io/badge/platform-Linux-FCC624?style=flat&logo=linux&logoColor=black)
[![License: MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

A C11 Linux driver-stack analyzer. It collects kernel modules, USB/PCI devices, and kernel logs, correlates them into a typed graph, and reports findings in JSON, YAML, CSV, or Markdown.

## Features

- Native collectors using `/proc/modules`, sysfs, `/dev/kmsg`, and netlink
- Shell fallback via `lsmod`, `lsusb`, `lspci`, and `dmesg`; container collection via `docker exec`
- Replayable evidence bundles and native `DADUMP01` event dumps
- Configurable YAML scenarios and snapshot schema `driveranalyzer/2`
- Findings: `source_unavailable`, `driver_log_error`, `driver_unbound`, `module_cycle`

## Build and test

Requires a C11 compiler, `make`, `pkg-config`, and `libyaml`. Live shell
collection also needs `lsmod`, `lsusb`, `lspci`, and `dmesg` from
`kmod`, `usbutils`, `pciutils`, and util-linux.

```sh
make            # build build/driveranalyzer
make test       # unit, fixture/CLI, and CLI smoke checks
./build/driveranalyzer --help
```

## Usage

```sh
./build/driveranalyzer analyze demo --format json
./build/driveranalyzer analyze files bundle --host lab-host --format json
./build/driveranalyzer analyze linux --window 1h --host lab-host
./build/driveranalyzer analyze linux --native --window 1h --host lab-host

# Capture events for replay on another machine
./build/driveranalyzer analyze linux --native --dump events.bin --out snapshot.json
./build/driveranalyzer analyze linux --replay events.bin --host lab-host

# Run scenarios and convert reports
./build/driveranalyzer run examples/analyze.yaml --out run.json
./build/driveranalyzer report run.json --format md --out run.md
```

Replay a directory of collected command output (for example the checked-in
`bundle/`) with `analyze files <dir> --platform linux --host <name> --out snapshot.json`. Native access may need elevated privileges; unavailable collectors become a `source_unavailable` finding instead of aborting analysis.

## Docker

```sh
docker compose build
docker compose run --rm analyzer analyze linux --native --host localhost
docker compose run --rm analyzer analyze demo --format csv
docker compose --profile container run --rm container-target \
  analyze container lab-runner
```

The `container-target` profile mounts the host Docker socket and CLI.

## Layout

```text
include/     Public C APIs and data types
src/         Collectors, engine, parsers, CLI, and reporters
container/   Container image
examples/    Sample lab configuration and scenario
bundle/      Sample evidence bundle for analyze files
tests/       Unit, fixture, replay, and CLI tests
```

For architecture, the source map, CI, and Docker details, see [docs/development.md](docs/development.md).
