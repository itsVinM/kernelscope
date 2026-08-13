# scopedriver

**Rust oscilloscope driver + signal analysis library, with a JSON CLI and a thin Python orchestrator.**

Drive 10 oscilloscope brands over async TCP (SCPI), capture waveforms, and analyze signals with DSP. The core is pure Rust; Python shells out to the compiled binary for orchestration and data analysis.

## Build

```bash
cargo build --release
# binary at target/release/scopedriver
```

## CLI

Everything is JSON in, JSON out — pipe it to `jq` or `python -m json.tool`.

```bash
# Instrument control
scopedriver brands                          # supported brands
scopedriver detect 192.168.1.15             # auto-detect brand
scopedriver query RIGOL 192.168.1.15 "*IDN?"
scopedriver waveform RIGOL 192.168.1.15 1   # channel 1 samples
scopedriver all-waveforms RIGOL 192.168.1.15

# Signal analysis (samples = JSON array of floats)
scopedriver signal fft samples.json 1000            # {frequencies_hz, magnitudes}
scopedriver signal psd samples.json 1000            # {frequencies_hz, power_density}
scopedriver signal stats samples.json               # 11 metrics
scopedriver signal thd samples.json 50 1000         # THD % at 50 Hz
scopedriver signal window samples.json blackman
scopedriver signal filter samples.json lowpass 0.3 2
scopedriver signal correlate a.json b.json

# Export
scopedriver save csv out.csv time.json data.json
scopedriver save h5 out.h5 time.json data.json   # requires --features hdf5
```

## Python orchestrator

Python is an orchestrator only — it runs the compiled exe as a subprocess and hands you data for analysis.

```python
import sys
sys.path.insert(0, "python")           # path to python/scopedriver.py
from scopedriver import brands, detect, query, waveform, all_waveforms, fft, stats, thd

print(brands())
scope_brand = detect("192.168.1.15")
raw = query(scope_brand, "192.168.1.15", "*IDN?")
data = waveform(scope_brand, "192.168.1.15", "1")

result = fft(data, sample_rate=1e6)   # computed in Rust
metrics = stats(data)                 # 11 metrics, computed in Rust
distortion = thd(data, 50, 1000)      # THD %
```

The wrapper covers the subcommands above; `signal window/filter/correlate` and `save csv/h5` are only exposed via the CLI.

## Library usage

```rust
use scopedriver::Oscilloscope;

let mut scope = Oscilloscope::from_ip("192.168.1.15", None, 5000).await?;
let data = scope.get_waveform("1").await?;
let stats = scopedriver::compute_stats(&data);
let (freqs, mags) = scopedriver::fft_analysis(&data, 1e6)?;
```

## Design

- `src/engine/oscilloscope.rs` — async SCPI over TCP, brand detection via `*IDN?`, YAML-driven per-brand command mapping (`src/engine/oscilloscope.yaml`)
- `src/signal/` — FFT, PSD, statistics, windowing, IIR filtering, THD, cross-correlation
- `src/engine/save.rs` — CSV + optional HDF5 export
- `src/main.rs` — the JSON CLI every other tool talks to

**Supported brands:** Rohde & Schwarz, Tektronix, Keysight, Rigol, Yokogawa, Siglent, LeCroy, GW Instek, Prodigit, Owon

## Testing

```bash
cargo test              # Rust unit tests
cargo fmt --check
cargo clippy -- -D warnings
```

CI runs all three on push/PR (`.github/workflows/ci.yml`).
