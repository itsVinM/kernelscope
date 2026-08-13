use std::path::PathBuf;

use clap::{Parser, Subcommand};
use scopedriver::Oscilloscope;
use serde_json::{json, Value};
use tokio::runtime::Runtime;

fn rt() -> Runtime {
    Runtime::new().expect("failed to create tokio runtime")
}

#[derive(Parser)]
#[command(
    name = "scopedriver",
    about = "Rust oscilloscope driver + signal analysis"
)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand)]
enum Command {
    /// List supported oscilloscope brands
    Brands,
    /// Detect the brand of an instrument on a TCP SCPI endpoint
    Detect {
        addr: String,
        #[arg(long, default_value_t = 5025)]
        port: u16,
        #[arg(long, default_value_t = 5000)]
        timeout_ms: u64,
    },
    /// Send one SCPI query and print the raw reply
    Query {
        brand: String,
        addr: String,
        cmd: String,
        #[arg(long, default_value_t = 5025)]
        port: u16,
        #[arg(long, default_value_t = 5000)]
        timeout_ms: u64,
    },
    /// Fetch a single channel waveform as JSON
    Waveform {
        brand: String,
        addr: String,
        channel: String,
        #[arg(long, default_value_t = 5025)]
        port: u16,
        #[arg(long, default_value_t = 5000)]
        timeout_ms: u64,
    },
    /// Fetch all active channels as JSON
    AllWaveforms {
        brand: String,
        addr: String,
        #[arg(long, default_value_t = 5025)]
        port: u16,
        #[arg(long, default_value_t = 5000)]
        timeout_ms: u64,
    },
    /// Signal processing (samples from a JSON file)
    Signal {
        #[command(subcommand)]
        cmd: SignalCmd,
    },
    /// Export data to CSV or HDF5
    Save {
        #[command(subcommand)]
        cmd: SaveCmd,
    },
}

#[derive(Subcommand)]
enum SignalCmd {
    Fft {
        samples: PathBuf,
        sample_rate: f64,
    },
    Psd {
        samples: PathBuf,
        sample_rate: f64,
    },
    Stats {
        samples: PathBuf,
    },
    Thd {
        samples: PathBuf,
        fundamental_hz: f64,
        sample_rate: f64,
    },
    Window {
        samples: PathBuf,
        window_type: String,
    },
    Filter {
        samples: PathBuf,
        filter_type: String,
        cutoff: f64,
        order: u32,
    },
    Correlate {
        a: PathBuf,
        b: PathBuf,
    },
}

#[derive(Subcommand)]
enum SaveCmd {
    Csv {
        out: PathBuf,
        time_axis: PathBuf,
        data: PathBuf,
    },
    H5 {
        out: PathBuf,
        time_axis: PathBuf,
        data: PathBuf,
    },
}

fn load_samples(path: &PathBuf) -> Result<Vec<f64>, String> {
    let raw = std::fs::read_to_string(path).map_err(|e| format!("read {}: {e}", path.display()))?;
    serde_json::from_str::<Vec<f64>>(&raw)
        .map_err(|e| format!("parse {} as JSON array of numbers: {e}", path.display()))
}

fn run(cli: Cli, r: &Runtime) -> Result<Value, String> {
    match cli.command {
        Command::Brands => {
            Ok(json!({ "brands": Oscilloscope::brands().map_err(|e| e.to_string())? }))
        }
        Command::Detect {
            addr,
            port,
            timeout_ms,
        } => r
            .block_on(Oscilloscope::detect_brand(&addr, port, timeout_ms))
            .map(|brand| json!({ "brand": brand }))
            .map_err(|e| e.to_string()),
        Command::Query {
            brand,
            addr,
            cmd,
            port,
            timeout_ms,
        } => {
            let mut scope = Oscilloscope::new(&brand, timeout_ms).map_err(|e| e.to_string())?;
            r.block_on(scope.connect(&addr, port))
                .map_err(|e| e.to_string())?;
            r.block_on(scope.query(&cmd))
                .map(|reply| json!({ "reply": reply }))
                .map_err(|e| e.to_string())
        }
        Command::Waveform {
            brand,
            addr,
            channel,
            port,
            timeout_ms,
        } => {
            let mut scope = Oscilloscope::new(&brand, timeout_ms).map_err(|e| e.to_string())?;
            r.block_on(scope.connect(&addr, port))
                .map_err(|e| e.to_string())?;
            r.block_on(scope.get_waveform(&channel))
                .map(|samples| json!({ "channel": channel, "samples": samples }))
                .map_err(|e| e.to_string())
        }
        Command::AllWaveforms {
            brand,
            addr,
            port,
            timeout_ms,
        } => {
            let mut scope = Oscilloscope::new(&brand, timeout_ms).map_err(|e| e.to_string())?;
            r.block_on(scope.connect(&addr, port))
                .map_err(|e| e.to_string())?;
            r.block_on(scope.get_all_waveforms())
                .map(|wf| {
                    json!({
                        "time_axis": wf.time_axis,
                        "data_matrix": wf.data_matrix,
                        "metadata": wf.metadata,
                    })
                })
                .map_err(|e| e.to_string())
        }
        Command::Signal { cmd } => match cmd {
            SignalCmd::Fft {
                samples,
                sample_rate,
            } => {
                let s = load_samples(&samples)?;
                scopedriver::fft_analysis(&s, sample_rate)
                    .map(|r| json!({ "frequencies_hz": r[0], "magnitudes": r[1] }))
            }
            SignalCmd::Psd {
                samples,
                sample_rate,
            } => {
                let s = load_samples(&samples)?;
                scopedriver::psd(&s, sample_rate)
                    .map(|r| json!({ "frequencies_hz": r[0], "power_density": r[1] }))
            }
            SignalCmd::Stats { samples } => {
                let s = load_samples(&samples)?;
                Ok(json!({ "stats": scopedriver::compute_stats(&s) }))
            }
            SignalCmd::Thd {
                samples,
                fundamental_hz,
                sample_rate,
            } => {
                let s = load_samples(&samples)?;
                scopedriver::thd(&s, fundamental_hz, sample_rate)
                    .map(|v| json!({ "thd_percent": v }))
            }
            SignalCmd::Window {
                samples,
                window_type,
            } => {
                let s = load_samples(&samples)?;
                scopedriver::apply_window(&s, &window_type).map(|w| json!({ "windowed": w }))
            }
            SignalCmd::Filter {
                samples,
                filter_type,
                cutoff,
                order,
            } => {
                let s = load_samples(&samples)?;
                scopedriver::apply_filter(&s, &filter_type, cutoff, order)
                    .map(|f| json!({ "filtered": f }))
            }
            SignalCmd::Correlate { a, b } => {
                let x = load_samples(&a)?;
                let y = load_samples(&b)?;
                Ok(json!({ "correlation": scopedriver::cross_correlation(&x, &y) }))
            }
        },
        Command::Save { cmd } => match cmd {
            SaveCmd::Csv {
                out,
                time_axis,
                data,
            } => {
                let t = load_samples(&time_axis)?;
                let d = load_samples(&data)?;
                scopedriver::engine::save::save_csv(
                    &out,
                    &t,
                    &[d],
                    &Default::default(),
                    &["ch1".to_string()],
                )
                .map(|path| json!({ "saved": path }))
            }
            SaveCmd::H5 {
                out,
                time_axis,
                data,
            } => {
                let t = load_samples(&time_axis)?;
                let d = load_samples(&data)?;
                scopedriver::engine::save::save_h5(
                    &out,
                    &t,
                    &[d],
                    &Default::default(),
                    &["ch1".to_string()],
                )
                .map(|path| json!({ "saved": path }))
            }
        },
    }
}

fn main() {
    let cli = Cli::parse();
    let r = rt();
    let out = run(cli, &r);

    match out {
        Ok(v) => println!("{v}"),
        Err(e) => {
            eprintln!("{}", json!({ "error": e }));
            std::process::exit(1);
        }
    }
}
