use clap::{Parser, Subcommand};
use scopedriver::{MockScope, Oscilloscope};
use serde_json::{json, Value};
use tokio::runtime::Runtime;

fn rt() -> Runtime {
    Runtime::new().expect("failed to create tokio runtime")
}

#[derive(Parser)]
#[command(
    name = "scopedriver",
    about = "Multi-brand oscilloscope driver over SCPI (Rust)"
)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand)]
enum Command {
    /// List the full multi-brand driver table (brands + SCPI command sets)
    Brands,
    /// Show the complete driver entry for one brand
    BrandInfo { brand: String },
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
    /// Drive the driver against the in-process fake instrument (no hardware
    /// needed): detect, read waveforms, and print a running log
    Demo {
        #[arg(long, default_value_t = 250)]
        interval_ms: u64,
        #[arg(long, default_value_t = 20)]
        frames: u64,
    },
}

fn run(cli: Cli, r: &Runtime) -> Result<Value, String> {
    match cli.command {
        Command::Brands => {
            let brands = Oscilloscope::brand_table().map_err(|e| e.to_string())?;
            Ok(json!({
                "brands": brands.iter().map(|b| json!({
                    "brand": b.brand,
                    "description": b.description,
                    "default_ip": b.default_ip,
                    "idn_pattern": b.idn_pattern,
                    "endian": b.endian,
                    "quirks": b.quirks,
                    "command_count": b.commands.len(),
                })).collect::<Vec<_>>(),
            }))
        }
        Command::BrandInfo { brand } => {
            let info = Oscilloscope::brand_info(&brand).map_err(|e| e.to_string())?;
            serde_json::to_value(&info).map_err(|e| format!("serialize: {e}"))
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
        Command::Demo { interval_ms, frames } => r.block_on(async {
            let mock = MockScope::start().await;
            let mut scope = Oscilloscope::from_ip(mock.addr(), Some(mock.port()), 5000)
                .await
                .map_err(|e| e.to_string())?;
            println!(
                "detected brand: {}  ({})",
                scope.brand(),
                scope.instrument_id()
            );
            let mut interval =
                tokio::time::interval(std::time::Duration::from_millis(interval_ms));
            for frame in 1..=frames {
                interval.tick().await;
                let wf = scope
                    .get_all_waveforms()
                    .await
                    .map_err(|e| e.to_string())?;
                let per_ch: Vec<String> = wf
                    .data_matrix
                    .iter()
                    .map(|d| {
                        let (mut mn, mut mx) = (f64::INFINITY, f64::NEG_INFINITY);
                        for &v in d {
                            mn = mn.min(v);
                            mx = mx.max(v);
                        }
                        format!("p-p {:.3}", mx - mn)
                    })
                    .collect();
                println!(
                    "frame {:>3}  brand {}  samples/ch {}  ch {}  {}",
                    frame,
                    scope.brand(),
                    wf.time_axis.len(),
                    per_ch.len(),
                    per_ch.join("  "),
                );
            }
            Ok(json!({ "frames": frames }))
        }),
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
