# driveranalyzer

A Linux driver-stack analyzer split into two layers:

- **C collector** (`c/`): the kernel boundary — procfs, sysfs, `/dev/kmsg`, netlink uevents, optional libudev and eBPF. It exposes a small, versioned C ABI (`c/include/da_collector.h`) returning flat POD events.
- **Rust engine** (`src/`, `crates/`): safe FFI wrappers, typed records, correlation into a `DriverGraph`, findings, and the CLI/JSON/YAML/CSV/Markdown reporting.

The shell-out Linux collector (`lsmod`, `lsusb`, `lspci`, `dmesg`) and the container `docker exec` path remain available. macOS support was removed in schema v2.

## Architecture

```
c/include/da_collector.h        stable C ABI (POD da_event, da_next)
c/src/                          proc_modules, sysfs (USB/PCI), kmsg, uevent, udev, bpf
        │
crates/da-collector-sys         cc + bindgen build, generated bindings, layout tests
crates/da-collector             safe wrapper: Collector -> Iterator<Result<Event, Error>>
        │
src/engine/native.rs            Event -> ModuleInfo / DriverBinding / LogRecord
src/engine/analyze.rs           DriverSource seam, parsers, DriverGraph, findings
src/engine/{config,report,scenario}.rs
src/main.rs                     clap CLI
```

`DriverSource::collect` returns typed `Collected` records, so the engine does not care whether a source shelled out to a tool, replayed a bundle, or ingested native events.

### Why C here

- The kernel UAPI boundary (netlink `sockaddr_nl`, `/dev/kmsg` record framing, future `libudev` and `libbpf`) is where C headers and `extern "C"` libraries live natively.
- A versioned POD C ABI is reusable from Python `ctypes`, Go `cgo`, or a container sidecar, not just this crate.
- `da_event` is layout-checked on every build: `_Static_assert`-style runtime checks plus `da-collector-sys` layout tests compare the C `sizeof`/`_Alignof` against Rust's `size_of`/`align_of`.

### Why Rust for the rest

Parsing, correlation, graph traversal, scenario execution, and serialization are memory-safe and typed in Rust. The C layer never sees JSON or YAML.

## Build and test

```sh
# Default: shell-out collector, portable (works on macOS for development)
cargo build --release
cargo test
cargo clippy --all-targets -- -D warnings

# Native Linux collector (requires clang + libclang for bindgen)
cargo test --features native
cargo clippy --features native --all-targets -- -D warnings
```

Optional features on `da-collector-sys` / `da-collector` (and root):

- `native` — build and link `c/`. Enables `DriverAnalyzer::linux_native`.
- `udev` — link `libudev` and enable the libudev enumeration collector.
- `ebpf` — link `libbpf`/`libelf`/`zlib` and enable the eBPF collector hook. The loadable programs and loader are the next phase; the ABI event kinds (`DA_EV_PROBE_FAILURE`, `DA_EV_LOCK_CONTENTION`, `DA_EV_MODULE_LOAD`) and `DA_SRC_EBPF` are already reserved.

## CLI

```sh
driveranalyzer devices --config examples/lab.yaml

driveranalyzer analyze sources --platform linux
driveranalyzer analyze sources --platform container --container lab-runner

# Shell-out (default)
driveranalyzer analyze linux --window 1h --host lab-host

# Native C collector
driveranalyzer analyze linux --native --window 1h --host lab-host

# Native capture, then unprivileged replay anywhere
driveranalyzer analyze linux --native --dump events.bin --out snapshot.json
driveranalyzer analyze linux --replay events.bin --host lab-host

driveranalyzer analyze container lab-runner --window 1h
driveranalyzer analyze files ./bundle --platform linux --host lab-host
driveranalyzer analyze demo --platform linux --format csv

driveranalyzer analyze summary --instrument mockanalyze
driveranalyzer analyze modules --instrument linux_native --config examples/lab.yaml
driveranalyzer analyze pci --instrument mockanalyze --format csv
driveranalyzer analyze bindings --instrument mockanalyze
driveranalyzer analyze logs --instrument mockanalyze
```

`--window` accepts a number followed by `m`, `h`, or `d` (for example `1h`, `24h`). Invalid windows are rejected before any command runs. `--replay` implies `--native`; `--dump` requires `--native`.

## Sources

Each source has a shell-out path and (for the Linux sources) a native C path.

| Source | Shell-out | Native C collector | Parsed into |
|---|---|---|---|
| modules | `lsmod` | `/proc/modules` | `ModuleInfo` |
| USB devices | `lsusb` | `/sys/bus/usb/devices/*` (`idVendor`, `idProduct`, `product`, `driver`) | `DriverBinding` (`bus=usb`) |
| PCI devices | `lspci -Dnnk` | `/sys/bus/pci/devices/*` (`vendor`, `device`, `class`, `driver`) | `DriverBinding` (`bus=pci`) |
| kernel log | `dmesg -T` | `/dev/kmsg` + `CLOCK_BOOTTIME` offset | `LogRecord` |
| container | `docker exec <name> cat ...` / `dmesg -T` | not applicable (host kernel differs) | typed by source |

Native collection per source:

- `lsmod` reads `/proc/modules`.
- `lsusb` walks `/sys/bus/usb/devices` (interface entries without `idVendor` are skipped).
- `lspci` walks `/sys/bus/pci/devices`; class names are derived from the PCI base class.
- `kernel_log` reads `/dev/kmsg` non-blocking and computes wall-clock timestamps from the realtime/boottime offset. If `/dev/kmsg` is unreadable (`dmesg_restrict` or missing `CAP_SYSLOG`), the source reports `source_unavailable`.
- `uevent` (opt-in, not in the default source list) binds `AF_NETLINK`/`NETLINK_KOBJECT_UEVENT` group 1 and drains pending events; this normally requires root or `CAP_NET_ADMIN`.
- `udev` (opt-in, `--features udev`) enumerates the `usb` subsystem through libudev.
- `ebpf` (opt-in, `--features ebpf`) is the reserved slot for ring-buffer events.

`ioctl` is deliberately not used for inventory: Linux device/driver state is exposed through sysfs and procfs, and PCI config space is a plain read of `/sys/bus/pci/devices/<bdf>/config`. ioctl is only relevant for narrower interfaces (for example `SIOCETHTOOL`).

## Snapshot (schema `driveranalyzer/2`)

Fields: `host`, `platform`, `collected_at`, `window`, `sources`, `modules`, `bindings`, `logs`, `findings`, `graph`.

Finding codes:

| Code | Severity | Meaning |
|---|---|---|
| `source_unavailable` | warning | a collector failed; source status carries the command and error |
| `driver_log_error` | error | a kernel log record mentions failure/error/timeout/disconnect/panic |
| `driver_unbound` | warning | a PCI/USB device has no driver (`driver == "unknown"`) |
| `module_cycle` | error | a cycle in the module `DependsOn` graph |

### Typed graph

`graph.nodes` are modules, USB/PCI devices, drivers, subsystems, and the kernel. `graph.edges` are:

- `depends_on` — module → module (from `used_by`)
- `binds` — device → driver
- `mentions` — kernel → subsystem for error log records

Findings are derived from the same graph the JSON exposes. CSV export writes `severity,code,target,message` when findings exist, otherwise falls back to a tabular record view.

## Evidence bundles

`analyze files <dir>` replays previously captured text output:

```sh
mkdir -p bundle
lsmod > bundle/modules.txt
lsusb > bundle/lsusb.txt
lspci -Dnnk > bundle/lspci.txt
dmesg -T > bundle/dmesg.txt

driveranalyzer analyze files bundle --platform linux --host lab-host --out snapshot.json
```

A bundle `lsusb.txt` that starts with `/proc/bus/usb/devices` records (`T:`) is parsed with the container format.

Native event dumps are a separate, binary format written by the C collector (`DADUMP01`). They include source-error events, so replay reproduces `source_unavailable` findings exactly.

## Docker

```sh
docker compose build
docker compose run --rm analyzer analyze linux --native --host localhost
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

## eBPF (phase 5, ABI reserved)

The collector ABI already carries the event kinds and source bit for eBPF. The intended split:

- `ebpf/*.bpf.c` compiled by clang (`-target bpf`) with CO-RE/BTF, linked into skeletons.
- The C collector loads the skeletons with libbpf, polls the ring buffers, and re-emits events through `da_next()` — one ABI, one dump/replay format.
- Planned probes: `module:module_load`, a kretprobe on `really_probe` for nonzero returns, and `lock:contention_begin/end`.

Known constraints before that lands:

- `lock:contention_begin/end` only exist on lockdep-enabled kernels (`CONFIG_LOCKDEP` / `CONFIG_DEBUG_LOCK_ALLOC`); production kernels often disable this, so an off-CPU fallback (`sched:sched_switch`) is needed.
- Probe failure has no stable tracepoint; `really_probe` is an internal symbol and needs CO-RE/kprobe compatibility handling.
- Loading needs `CAP_BPF` + `CAP_PERFMON` (or root) and kernel BTF. Replay remains the unprivileged, deterministic test path.
