use std::path::{Path, PathBuf};
use std::time::Duration;

use clap::{Args, Parser, Subcommand, ValueEnum};
use scopedriver::engine::config::{InstrumentConfig, LabConfig};
use scopedriver::engine::debug::{
    DebugClient, DebugHandle, DebugStatus, LogEvent, MockDebugTarget,
};
use scopedriver::engine::dialect::DialectTable;
use scopedriver::engine::error::LabError;
use scopedriver::engine::report::{
    error_envelope, markdown_from_value, waveform_csv, write_text, Envelope,
};
use scopedriver::engine::scenario::LabRunner;
use scopedriver::{MockScope, Oscilloscope, Scenario};
use serde_json::{json, Value};
use tokio::runtime::Runtime;

fn rt() -> Runtime {
    Runtime::new().expect("failed to create tokio runtime")
}

type WaveformCsv = (Vec<f64>, Vec<u8>, Vec<Vec<f64>>);

fn parse_u64(s: &str) -> Result<u64, String> {
    let s = s.trim();
    if let Some(hex) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        u64::from_str_radix(hex, 16).map_err(|e| e.to_string())
    } else {
        s.parse::<u64>().map_err(|e| e.to_string())
    }
}

fn parse_u32(s: &str) -> Result<u32, String> {
    let s = s.trim();
    if let Some(hex) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        u32::from_str_radix(hex, 16).map_err(|e| e.to_string())
    } else {
        s.parse::<u32>().map_err(|e| e.to_string())
    }
}

#[derive(Clone, Copy, Debug, ValueEnum)]
enum OutputFormat {
    Json,
    Yaml,
    Csv,
}

#[derive(Clone, Copy, Debug, ValueEnum)]
enum ReportFormat {
    Md,
    Csv,
}

#[derive(Parser)]
#[command(
    name = "scopedriver",
    about = "Lab backend: multi-brand oscilloscope driver + low-level debug adapter"
)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Debug, Subcommand)]
enum Command {
    /// List configured instruments
    Devices {
        #[arg(long)]
        config: Option<PathBuf>,
    },
    /// Oscilloscope backend
    Scope(ScopeArgs),
    /// Low-level debug backend
    Debug(DebugArgs),
    /// Run a YAML capture/debug scenario
    Run {
        scenario: PathBuf,
        #[arg(long)]
        config: Option<PathBuf>,
        #[arg(long, value_enum, default_value_t = OutputFormat::Json)]
        format: OutputFormat,
        #[arg(long)]
        out: Option<PathBuf>,
    },
    /// Convert a JSON envelope/report to Markdown or CSV
    Report {
        input: PathBuf,
        #[arg(long, value_enum, default_value_t = ReportFormat::Md)]
        format: ReportFormat,
        #[arg(long)]
        out: Option<PathBuf>,
    },
}

#[derive(Debug, Args)]
struct ScopeArgs {
    #[command(subcommand)]
    command: ScopeCommand,
}

#[derive(Debug, Subcommand)]
enum ScopeCommand {
    /// List brands from the YAML dialect table
    Brands,
    /// Show one brand's SCPI command set
    BrandInfo { brand: String },
    /// Detect a brand from *IDN? on a TCP SCPI endpoint
    Detect {
        addr: String,
        #[arg(long, default_value_t = 5025)]
        port: u16,
        #[arg(long, default_value_t = 5000)]
        timeout_ms: u64,
    },
    /// Send one SCPI query and print the reply
    Query {
        brand: String,
        addr: String,
        cmd: String,
        #[arg(long, default_value_t = 5025)]
        port: u16,
        #[arg(long, default_value_t = 5000)]
        timeout_ms: u64,
    },
    /// Capture waveforms from selected channels
    Capture {
        brand: String,
        addr: String,
        #[arg(long, num_args = 1.., default_values_t = vec![1u8])]
        channels: Vec<u8>,
        #[arg(long, default_value_t = 5025)]
        port: u16,
        #[arg(long, default_value_t = 5000)]
        timeout_ms: u64,
    },
    /// Run against the in-process fake instrument (no hardware)
    Demo {
        #[arg(long, default_value_t = 250)]
        interval_ms: u64,
        #[arg(long, default_value_t = 20)]
        frames: u64,
    },
}

#[derive(Debug, Args)]
struct DebugArgs {
    #[command(subcommand)]
    command: DebugCommand,
}

#[derive(Debug, Subcommand)]
enum DebugCommand {
    /// Show the JSON-lines debug probe contract
    Protocol,
    /// Read target status
    Status {
        #[arg(long, default_value = "mockdebug")]
        instrument: String,
        #[arg(long)]
        config: Option<PathBuf>,
    },
    /// Read a 32-bit register
    Read32 {
        addr: String,
        #[arg(long, default_value = "mockdebug")]
        instrument: String,
        #[arg(long)]
        config: Option<PathBuf>,
    },
    /// Write a 32-bit register
    Write32 {
        addr: String,
        value: String,
        #[arg(long, default_value = "mockdebug")]
        instrument: String,
        #[arg(long)]
        config: Option<PathBuf>,
    },
    /// Step the target
    Step {
        #[arg(default_value_t = 1)]
        count: u64,
        #[arg(long, default_value = "mockdebug")]
        instrument: String,
        #[arg(long)]
        config: Option<PathBuf>,
    },
    /// Halt the target
    Halt {
        #[arg(long, default_value = "mockdebug")]
        instrument: String,
        #[arg(long)]
        config: Option<PathBuf>,
    },
    /// Resume the target
    Resume {
        #[arg(long, default_value = "mockdebug")]
        instrument: String,
        #[arg(long)]
        config: Option<PathBuf>,
    },
}

fn load_config(path: Option<&Path>) -> Result<LabConfig, LabError> {
    match path {
        Some(p) => LabConfig::from_file(p),
        None => LabConfig::default_config(),
    }
}

async fn debug_handle(config: &LabConfig, name: &str) -> Result<DebugHandle, LabError> {
    match config.instruments.get(name) {
        Some(InstrumentConfig::MockDebug { target }) => Ok(DebugHandle::Mock(
            MockDebugTarget::new(target.clone().unwrap_or_else(|| name.to_string())),
        )),
        Some(InstrumentConfig::Debug {
            addr,
            port,
            timeout_ms,
        }) => Ok(DebugHandle::Tcp(
            DebugClient::connect(addr, *port, *timeout_ms).await?,
        )),
        Some(_) => Err(LabError::Config(format!(
            "instrument '{name}' is not a debug target"
        ))),
        None => Err(LabError::Config(format!("unknown instrument '{name}'"))),
    }
}

fn env(command: &str, target: &str, data: Value) -> Envelope<Value> {
    Envelope::ok(command, target, data)
}

async fn scope_command(cmd: ScopeCommand) -> Result<Envelope<Value>, LabError> {
    let table = DialectTable::load()?;
    match cmd {
        ScopeCommand::Brands => {
            let entries = table
                .brands()
                .iter()
                .map(|b| {
                    let info = table.brand_info(b).unwrap();
                    json!({
                        "brand": info.brand,
                        "idn_pattern": info.idn_pattern,
                        "endian": info.endian,
                        "commands": info.commands.len(),
                    })
                })
                .collect::<Vec<_>>();
            Ok(env(
                "scope brands",
                "dialect-table",
                json!({ "default_port": table.default_port(), "brands": entries }),
            ))
        }
        ScopeCommand::BrandInfo { brand } => {
            let info = table.brand_info(&brand)?;
            Ok(env(
                "scope brand-info",
                &brand,
                serde_json::to_value(info).map_err(LabError::Json)?,
            ))
        }
        ScopeCommand::Detect {
            addr,
            port,
            timeout_ms,
        } => {
            let mut scope = Oscilloscope::new().with_timeout(timeout_ms);
            scope.connect(&addr, Some(port)).await?;
            let idn = scope.query("*IDN?").await;
            scope.disconnect().await;
            let idn = idn?;
            let brand = table.detect(&idn)?;
            Ok(env(
                "scope detect",
                &addr,
                json!({ "idn": idn, "brand": brand }),
            ))
        }
        ScopeCommand::Query {
            brand,
            addr,
            cmd,
            port,
            timeout_ms,
        } => {
            let mut scope = Oscilloscope::new().with_timeout(timeout_ms);
            scope.connect(&addr, Some(port)).await?;
            let reply = scope.query(&cmd).await;
            scope.disconnect().await;
            let reply = reply?;
            Ok(env(
                "scope query",
                &format!("{brand}@{addr}:{port}"),
                json!({ "command": cmd, "reply": reply }),
            ))
        }
        ScopeCommand::Capture {
            brand,
            addr,
            channels,
            port,
            timeout_ms,
        } => {
            let mut scope = Oscilloscope::new().with_timeout(timeout_ms);
            scope.connect(&addr, Some(port)).await?;
            let wf = scope.get_all_waveforms(&channels).await;
            scope.disconnect().await;
            let wf = wf?;
            Ok(env(
                "scope capture",
                &format!("{brand}@{addr}:{port}"),
                json!({
                    "time_axis": wf.time_axis,
                    "data_matrix": wf.data_matrix,
                    "channels": wf.channels,
                    "failed": wf.failed,
                    "sample_rate": wf.sample_rate,
                }),
            ))
        }
        ScopeCommand::Demo {
            interval_ms,
            frames,
        } => {
            let mock = MockScope::builder()
                .active_channels(&[1u8, 2u8])
                .build()
                .await;
            let mut scope = Oscilloscope::new().with_timeout(5000);
            scope.connect(mock.addr(), Some(mock.port())).await?;
            let idn = scope.query("*IDN?").await?;
            let brand = table.detect(&idn)?;
            let mut logs = Vec::new();
            let mut interval = tokio::time::interval(Duration::from_millis(interval_ms));
            let mut captured = 0usize;
            for frame in 1..=frames {
                interval.tick().await;
                let wf = scope.get_all_waveforms(&[1u8, 2u8]).await?;
                captured = wf.time_axis.len();
                logs.push(LogEvent::new(
                    "info",
                    "mock-scope",
                    "demo-frame",
                    format!(
                        "frame {frame}: {} channels, {captured} samples/channel",
                        wf.data_matrix.len()
                    ),
                ));
            }
            scope.disconnect().await;
            mock.shutdown();
            Ok(env(
                "scope demo",
                &brand,
                json!({ "frames": frames, "samples_per_channel": captured }),
            )
            .with_logs(logs))
        }
    }
}

async fn debug_command(cmd: DebugArgs) -> Result<Envelope<Value>, LabError> {
    match cmd.command {
        DebugCommand::Protocol => Ok(env(
            "debug protocol",
            "json-lines",
            json!({
                "transport": "newline-delimited JSON over TCP",
                "request": {
                    "op": ["status", "read32", "write32", "step", "halt", "resume"],
                    "addr": "u64, required for read32/write32",
                    "value": "u32, required for write32",
                    "count": "u64, optional for step",
                },
                "response": {
                    "ok": "bool",
                    "data": "JSON value",
                    "error": "string when ok=false",
                },
            }),
        )),
        DebugCommand::Status { instrument, config } => {
            let cfg = load_config(config.as_deref())?;
            let mut handle = debug_handle(&cfg, &instrument).await?;
            let status = handle.status().await;
            let logs = handle.logs();
            let status: DebugStatus = status?;
            Ok(env(
                "debug status",
                &handle.target(),
                serde_json::to_value(status).map_err(LabError::Json)?,
            )
            .with_logs(logs))
        }
        DebugCommand::Read32 {
            addr,
            instrument,
            config,
        } => {
            let addr = parse_u64(&addr).map_err(LabError::Debug)?;
            let cfg = load_config(config.as_deref())?;
            let mut handle = debug_handle(&cfg, &instrument).await?;
            let value = handle.read32(addr).await;
            let logs = handle.logs();
            let value = value?;
            Ok(env(
                "debug read32",
                &handle.target(),
                json!({ "addr": addr, "value": value }),
            )
            .with_logs(logs))
        }
        DebugCommand::Write32 {
            addr,
            value,
            instrument,
            config,
        } => {
            let addr = parse_u64(&addr).map_err(LabError::Debug)?;
            let value = parse_u32(&value).map_err(LabError::Debug)?;
            let cfg = load_config(config.as_deref())?;
            let mut handle = debug_handle(&cfg, &instrument).await?;
            let result = handle.write32(addr, value).await;
            let logs = handle.logs();
            result?;
            Ok(env(
                "debug write32",
                &handle.target(),
                json!({ "addr": addr, "value": value }),
            )
            .with_logs(logs))
        }
        DebugCommand::Step {
            count,
            instrument,
            config,
        } => {
            let cfg = load_config(config.as_deref())?;
            let mut handle = debug_handle(&cfg, &instrument).await?;
            let cycles = handle.step(count).await;
            let logs = handle.logs();
            let cycles = cycles?;
            Ok(env(
                "debug step",
                &handle.target(),
                json!({ "count": count, "cycles": cycles }),
            )
            .with_logs(logs))
        }
        DebugCommand::Halt { instrument, config } => {
            let cfg = load_config(config.as_deref())?;
            let mut handle = debug_handle(&cfg, &instrument).await?;
            let result = handle.halt().await;
            let logs = handle.logs();
            result?;
            Ok(env("debug halt", &handle.target(), json!({ "halted": true })).with_logs(logs))
        }
        DebugCommand::Resume { instrument, config } => {
            let cfg = load_config(config.as_deref())?;
            let mut handle = debug_handle(&cfg, &instrument).await?;
            let result = handle.resume().await;
            let logs = handle.logs();
            result?;
            Ok(env("debug resume", &handle.target(), json!({ "halted": false })).with_logs(logs))
        }
    }
}

fn first_waveform(value: &Value) -> Option<WaveformCsv> {
    let steps = value.get("data")?.get("steps")?.as_array()?;
    for step in steps {
        let data = step.get("data")?;
        let time = data.get("time_axis")?.as_array()?;
        let matrix = data.get("data_matrix")?.as_array()?;
        let channels = data.get("channels")?.as_array()?;
        let time = time.iter().filter_map(|v| v.as_f64()).collect::<Vec<_>>();
        let matrix = matrix
            .iter()
            .filter_map(|c| c.as_array())
            .map(|c| c.iter().filter_map(|v| v.as_f64()).collect::<Vec<_>>())
            .collect::<Vec<_>>();
        let channels = channels
            .iter()
            .filter_map(|v| v.as_u64())
            .map(|v| v as u8)
            .collect();
        if !time.is_empty() && !matrix.is_empty() {
            return Some((time, channels, matrix));
        }
    }
    None
}

fn emit(
    envelope: &Envelope<Value>,
    format: OutputFormat,
    out: Option<&Path>,
) -> Result<(), LabError> {
    let value = serde_json::to_value(envelope).map_err(LabError::Json)?;
    let text = match format {
        OutputFormat::Yaml => envelope.to_yaml()?,
        OutputFormat::Csv => {
            let (time, channels, matrix) = first_waveform(&value)
                .ok_or_else(|| LabError::Report("no waveform data found for CSV output".into()))?;
            waveform_csv(&time, &channels, &matrix)?
        }
        OutputFormat::Json => envelope.to_json()?,
    };
    match out {
        Some(path) => write_text(path, &text),
        None => {
            println!("{text}");
            Ok(())
        }
    }
}

fn run(cli: Cli, r: &Runtime) -> Result<(), LabError> {
    match cli.command {
        Command::Devices { config } => {
            let cfg = load_config(config.as_deref())?;
            let mut names = cfg.instruments.keys().cloned().collect::<Vec<_>>();
            names.sort();
            let list = names
                .into_iter()
                .map(|name| {
                    let kind = match cfg.instruments.get(&name) {
                        Some(InstrumentConfig::Scope { .. }) => "scope",
                        Some(InstrumentConfig::Debug { .. }) => "debug",
                        Some(InstrumentConfig::MockDebug { .. }) => "mock_debug",
                        None => "unknown",
                    };
                    json!({ "name": name, "kind": kind })
                })
                .collect::<Vec<_>>();
            emit(
                &env("devices", "config", json!(list)),
                OutputFormat::Json,
                None,
            )
        }
        Command::Scope(args) => {
            let result = r.block_on(scope_command(args.command))?;
            emit(&result, OutputFormat::Json, None)
        }
        Command::Debug(args) => {
            let result = r.block_on(debug_command(args))?;
            emit(&result, OutputFormat::Json, None)
        }
        Command::Run {
            scenario,
            config,
            format,
            out,
        } => {
            let scenario = Scenario::from_file(&scenario)?;
            let cfg = load_config(config.as_deref())?;
            let mut runner = LabRunner::new(cfg);
            let result = r.block_on(runner.run(&scenario))?;
            let envelope = env(
                "run",
                &scenario.name,
                serde_json::to_value(result).map_err(LabError::Json)?,
            );
            emit(&envelope, format, out.as_deref())
        }
        Command::Report { input, format, out } => {
            let text = std::fs::read_to_string(&input).map_err(|e| LabError::Io(e.to_string()))?;
            let value: Value = serde_json::from_str(&text).map_err(LabError::Json)?;
            let text = match format {
                ReportFormat::Md => markdown_from_value("scopedriver report", &value)?,
                ReportFormat::Csv => {
                    let (time, channels, matrix) = first_waveform(&value).ok_or_else(|| {
                        LabError::Report("no waveform data found for CSV output".into())
                    })?;
                    waveform_csv(&time, &channels, &matrix)?
                }
            };
            match out {
                Some(path) => write_text(&path, &text),
                None => {
                    println!("{text}");
                    Ok(())
                }
            }
        }
    }
}

fn main() {
    let cli = Cli::parse();
    let r = rt();
    if let Err(e) = run(cli, &r) {
        println!("{}", error_envelope("scopedriver", &e.to_string()));
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_scope_brands() {
        let cli = Cli::try_parse_from(["scopedriver", "scope", "brands"]).unwrap();
        assert!(matches!(cli.command, Command::Scope(_)));
    }

    #[test]
    fn parses_debug_read32_with_hex() {
        let cli = Cli::try_parse_from(["scopedriver", "debug", "read32", "0x80000000"]).unwrap();
        match cli.command {
            Command::Debug(args) => match args.command {
                DebugCommand::Read32 { addr, .. } => {
                    assert_eq!(parse_u64(&addr).unwrap(), 0x8000_0000);
                }
                other => panic!("unexpected debug command: {other:?}"),
            },
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn parses_hex_and_decimal() {
        assert_eq!(parse_u64("0x10").unwrap(), 16);
        assert_eq!(parse_u64("32").unwrap(), 32);
        assert_eq!(parse_u32("0xff").unwrap(), 255);
    }
}
