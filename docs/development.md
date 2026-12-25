# KernelScope Development Guide

KernelScope (`driveranalyzer`) is a C11 CLI for collecting a Linux driver-stack
snapshot, correlating modules/devices/logs, and emitting findings as JSON,
YAML, CSV or Markdown. This guide covers the internal pipeline, source map,
local/CI testing, and Docker setup.

## Architecture

```text
main.c: CLI parsing and command dispatch
  devices | analyze sources|linux|container|files|demo|summary|...
  run <scenario.yaml> | report <json>
        │
        ▼
da_analyzer_* constructors (src/analyze.c)
  backend: LINUX | CONTAINER | FILES | MOCK | NATIVE
        │
        ▼  collect each configured source into a typed da_snapshot
  source status (ok/error, record count)
  modules[]   (name, size, refs, used_by)
  bindings[]  (USB/PCI object, bus, driver, IDs, class)
  logs[]      (timestamp, process, subsystem, category, message)
        │
        ▼
da_analyzer_snapshot()
  ├─ da_build_graph(): nodes module/usb_device/pci_device/driver/subsystem/kernel
  │                    edges binds / depends_on / mentions
  ├─ append_record_findings(): source_unavailable, driver_log_error,
  │                            driver_unbound
  └─ da_graph_findings(): DFS over module depends_on edges -> module_cycle
        │
        ▼
da_snapshot_to_value() -> envelope (report.c) -> JSON/YAML/CSV/Markdown
```

### Collection backends

- **Shell backend (`DA_BACKEND_LINUX`)** runs `lsmod`, `lsusb`,
  `lspci -Dnnk` and `dmesg -T` through `da_run_command` and parses the text in
  `analyze.c` (`da_parse_modules`, `da_parse_lsusb`, `da_parse_lspci`,
  `da_parse_dmesg`). Source failures are recorded as statuses instead of
  aborting the whole run.
- **Container backend (`DA_BACKEND_CONTAINER`)** uses `docker exec` to read
  `/proc/modules`, `/proc/bus/usb/devices` and `dmesg -T` inside the named
  container. PCI collection is not supported for containers and becomes a
  `source_unavailable` finding.
- **Files backend (`DA_BACKEND_FILES`)** replays a saved directory containing
  `modules.txt`, `lsusb.txt`, `lspci.txt` and `dmesg.txt`. USB files may use
  either `lsusb` output or `/proc/bus/usb/devices` format.
- **Mock backend (`DA_BACKEND_MOCK`)** parses built-in fixture strings and
  backs `analyze demo` and `run examples/analyze.yaml`.
- **Native backend (`DA_BACKEND_NATIVE`)** uses the C collector ABI described
  below; it is the only backend with a binary event dump/replay path.

### Native collector and event stream

`include/da_collector.h` defines `da_open`/`da_next`/`da_close` and a fixed-size
`da_event` record with positional string slices and three numeric slots.
`src/api.c` owns a `da_queue` of owned events and runs the collector functions
in `src/`:

- `proc_modules.c` reads `/proc/modules`;
- `sysfs.c` walks `/sys/bus/usb/devices` and `/sys/bus/pci/devices`;
- `kmsg.c` reads `/dev/kmsg` (up to 4 MiB, default 2000 records);
- `uevent.c` implements a netlink uevent collector;
- `udev.c` is compiled only when `DA_WITH_UDEV` is defined (otherwise it
  returns `ENOTSUP`);
- `bpf.c` is a stub returning `ENOTSUP`; the eBPF/Rust-era comments in this
  file and in `da_collector.h` describe a planned integration, not current
  active behavior.

`src/native.c` opens the collector, drains events into an in-memory cache, maps
event kinds to snapshot records, and turns `DA_EV_SOURCE_ERROR` into the
per-source error that becomes a `source_unavailable` finding. `--dump` writes
a `DADUMP01`-magic, version-1 binary event stream in `queue.c`; `--replay`
loads the same stream so analysis can be reproduced on another machine. The
default native paths request `PROC | SYSFS_USB | SYSFS_PCI | KMSG`.

### Parsing, graphs and reports

`src/analyze.c` builds the graph, computes module dependency cycles and creates
findings. Findings currently produced are `source_unavailable` (warning),
`driver_log_error` (error), `driver_unbound` (warning, when a device has no
known driver) and `module_cycle` (error). `src/report.c` emits JSON or YAML
envelopes, converts CSV, and turns a JSON envelope into Markdown/CSV via
`report`. `src/value.c` implements the tagged `da_value` tree plus JSON/YAML
I/O; YAML parsing is backed by libyaml in `src/yaml.c`. `src/scenario.c` and
`src/config.c` parse YAML scenarios and lab/config files. `src/main.c` contains
all CLI subcommands and envelope emission; `src/util.c` has buffers, safe
allocation, file/process helpers and string utilities.

### Current verification scope

`make test` builds and runs two layers of automated checks before the CLI smoke
commands:

- `tests/test_kernelscope.c` links the engine directly and checks the parser
  edge cases (`lsmod` comma-separated users, `lsusb`/proc USB formats, PCI IDs
  and drivers, dmesg timestamps), graph nodes/edges and module-cycle findings,
  the files backend on complete and partial bundles, mock scenario/config
  parsing, JSON/YAML/CSV/Markdown report conversion, the `DADUMP01` queue
  round-trip, and native replay including a recorded source error and
  `source_unavailable` finding.
- `tests/cli_test.sh` runs the binary against fixture bundles and checks JSON,
  YAML, CSV, Markdown, batch `run`, `report`, and error-envelope output.
- The original `analyze demo` and `analyze summary` smoke commands still run.

These checks are hermetic: they use checked-in fixtures and generated replay
dumps rather than host `lsmod`/`dmesg`/Docker access, so they run on Linux CI
and macOS developer machines. They do not integration-test live sysfs, kmsg,
udev, netlink, eBPF, `/dev/kmsg` privileges, Docker collection, or the
container backend; verify those manually on a Linux host or via the Docker
lab. `src/bpf.c` remains an `ENOTSUP` stub.

## Code map

| Path | Responsibility |
|---|---|
| `include/da_engine.h` | Snapshot, graph, finding, analyzer and CLI-facing types |
| `include/da_collector.h` | Event-stream C ABI (event kinds, options, context API) |
| `include/da_value.h` | Tagged JSON/YAML value tree and JSON/YAML helpers |
| `include/da_macros.h`, `include/da_util.h` | Shared macros, buffers, utility declarations |
| `src/main.c` | CLI parsing, subcommands, output/error envelopes |
| `src/analyze.c` | Backends, parsers, snapshot graph, findings, payload views |
| `src/native.c` | Bridge from collector events to snapshot records, replay/dump cache |
| `src/api.c`, `src/queue.c` | Collector lifecycle and event queue/dump/replay |
| `src/proc_modules.c`, `sysfs.c`, `kmsg.c`, `uevent.c`, `udev.c`, `bpf.c` | Collectors |
| `src/config.c`, `scenario.c`, `yaml.c`, `value.c` | Config/scenario parsing and data serialization |
| `src/report.c`, `src/util.c` | Envelope/text emission, CSV/Markdown, shared helpers |
| `examples/` | `analyze.yaml` scenario and `lab.yaml` configured analyzer sample |
| `bundle/` | Sample `modules.txt`, `lsusb.txt`, `lspci.txt`, `dmesg.txt` evidence bundle |
| `tests/test_kernelscope.c`, `tests/cli_test.sh` | Unit/replay/backend tests and fixture-based CLI contract tests |
| `tests/fixtures/` | Complete and partial evidence bundles used by the tests |
| `container/Dockerfile`, `compose.yaml` | Image and Compose lab environment |

## Local development

Requirements: a C11 compiler, `make`, `pkg-config`, `libyaml` development
headers/libraries, and (for shell collection) `lsmod`, `lsusb`, `lspci` and
`dmesg` from `kmod`, `usbutils`, `pciutils` and util-linux.

```sh
make                       # build build/driveranalyzer
make test                  # unit + replay + fixture/CLI tests and smoke checks
./build/driveranalyzer --help

# Fixture bundle and basic analysis
./build/driveranalyzer analyze files bundle --host lab-host --format json
./build/driveranalyzer analyze demo --format json
./build/driveranalyzer analyze linux --window 1h --host lab-host
./build/driveranalyzer analyze linux --native --window 1h --host lab-host

# Capture native events and replay them elsewhere
./build/driveranalyzer analyze linux --native --dump events.bin --out snapshot.json
./build/driveranalyzer analyze linux --replay events.bin --host lab-host

# Scenario and report conversion
./build/driveranalyzer run examples/analyze.yaml --out run.json
./build/driveranalyzer report run.json --format md --out run.md
```

Native collection may need elevated privileges for `/dev/kmsg` and sysfs
access; unavailable sources are reported per source and as findings rather
than crashing. `analyze files <dir>` expects the four text files listed above.
`analyze container <NAME>` requires the Docker CLI and a reachable daemon.

## CI (`.github/workflows/ci.yml`)

The workflow runs on pushes to `main` and pull requests in a single `c` job:

- runner: `ubuntu-latest` with `container: rockylinux:9`;
- installs `dnf-plugins-core`, enables the CRB repository, and installs
  `git`, `gcc`, `make`, `pkgconf-pkg-config` and `libyaml-devel` (the minimal
  Rocky image has CRB disabled, so `libyaml-devel` is otherwise unavailable);
- runs `make clean && make`, then `make test`, which builds
  `build/test_kernelscope`, runs unit/fixture/replay tests and
  `tests/cli_test.sh` against the binary, then runs the two smoke commands.

CI does not use Docker Compose and does not access live kernel collectors,
udev/netlink/eBPF, or Docker. Those remain manual Linux checks. The local
source tree may contain generated `build/` objects from previous local builds;
they are ignored by Git and `make clean` removes them.

## Docker (`container/Dockerfile`, `compose.yaml`)

The image is a two-stage Debian bookworm-slim build:

1. **Builder**: installs `build-essential`, `pkg-config`, `libyaml-dev`, copies
   `Makefile`, `include/` and `src/`, and runs `make`.
2. **Runtime**: installs `ca-certificates`, `kmod`, `usbutils` and `pciutils`
   (the shell collectors), copies `/src/build/driveranalyzer` to
   `/usr/local/bin/driveranalyzer`, sets `WORKDIR /work`, and uses
   `ENTRYPOINT ["driveranalyzer"]` with `--help` as the default command.

`compose.yaml` defines:

- **`analyzer`**: builds the image from the repository root using
  `container/Dockerfile`, mounts `./bundle` read-only at `/work/bundle` and
  `./examples` read-only at `/work/examples`, and runs with `/work` as the
  working directory.
- **`container-target`** (profile `container`): same image, plus
  `/var/run/docker.sock` and `/usr/bin/docker` mounted from the host so
  `analyze container <NAME>` can inspect sibling containers.

Typical usage:

```sh
docker compose build
docker compose run --rm analyzer analyze demo --format csv
docker compose run --rm analyzer analyze linux --native --host localhost
docker compose --profile container run --rm container-target \
  analyze container lab-runner
```

Why Docker: it gives a reproducible C11/libyaml build and bundles the Linux
inspection tools without requiring them on the host. The runtime image stays
small by separating the compiler stage from runtime tools. The
`container-target` profile is privileged in effect (host Docker socket and
CLI); use it only in a trusted local lab, not on untrusted input.
