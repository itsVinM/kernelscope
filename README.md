# scopedriver

**Multi-brand oscilloscope driver in Rust.** One async TCP/SCPI driver that talks to 10 oscilloscope brands — auto-detects the make from the `*IDN?` reply, then speaks each brand's dialect from a declarative YAML command table.

## Why

SCPI is the common wire protocol, but every vendor spells the commands differently — byte order, waveform formats, even which settings exist. This driver captures that knowledge once per brand in one YAML table, and the Rust code stays identical across instruments.

## Build

```bash
cargo build --release
# binary at target/release/scopedriver
```

## CLI

Everything is JSON out — pipe it to `jq` or `python -m json.tool`.

```bash
# The multi-brand driver
scopedriver brands                              # full driver table: 10 brands + command sets
scopedriver brand-info RIGOL                    # one brand's complete SCPI command set
scopedriver detect 192.168.1.15                 # auto-detect brand from *IDN?
scopedriver query RIGOL 192.168.1.15 "*IDN?"    # send one SCPI query
scopedriver waveform RIGOL 192.168.1.15 1       # one channel of samples
scopedriver all-waveforms RIGOL 192.168.1.15    # all active channels as JSON

# No hardware? The built-in fake instrument drives the whole driver.
scopedriver demo                                # detect + stream frames against the mock
```

## Library usage

```rust
use scopedriver::Oscilloscope;

// Detect the brand, open the connection, read waveforms.
let mut scope = Oscilloscope::from_ip("192.168.1.15", None, 5000).await?;
let wf = scope.get_all_waveforms().await?;

// Or inspect the driver table without touching hardware.
for b in Oscilloscope::brand_table()? {
    println!("{} — {} ({} commands)", b.brand, b.description, b.commands.len());
}
```

## Design

- `src/engine/oscilloscope.rs` — async SCPI over TCP: brand detection via `*IDN?`, per-brand settings/gettings dispatch, waveform capture (ASCII and SCPI binary blocks, per-brand endian)
- `src/engine/oscilloscope.yaml` — the driver table: one entry per brand with description, default IP, `*IDN?` match pattern, byte endian, quirks, and 25+ SCPI command templates
- `src/engine/mock.rs` — an in-process fake instrument (`*IDN?` + binary waveform), so the driver is testable and demo-able without hardware
- `src/main.rs` — the JSON CLI

**Supported brands:** Rohde & Schwarz, Tektronix, Keysight, Rigol, Yokogawa, Siglent, LeCroy, GW Instek, Prodigit, Owon

## Adding a brand

Add one YAML entry to `src/engine/oscilloscope.yaml`. The driver picks it up automatically — no Rust changes.

## Testing

```bash
cargo test              # driver tests, including *IDN? detection against the mock
cargo fmt --check
cargo clippy -- -D warnings
```

CI runs all three on push/PR (`.github/workflows/ci.yml`).
