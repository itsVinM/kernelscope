use std::path::{Path, PathBuf};

use clap::{Args, Parser, Subcommand, ValueEnum};
use driveranalyzer::engine::analyze::{DriverAnalyzer, Finding, Platform, Severity};
use driveranalyzer::engine::config::{InstrumentConfig, LabConfig};
use driveranalyzer::engine::error::LabError;
use driveranalyzer::engine::log::LogEvent;
use driveranalyzer::engine::report::{
    error_envelope, findings_csv, markdown_from_value, write_text, Envelope,
};
use driveranalyzer::engine::scenario::LabRunner;
use driveranalyzer::Scenario;
use serde_json::{json, Value};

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

#[derive(Clone, Copy, Debug, ValueEnum)]
enum PlatformArg {
    Linux,
    Container,
}

impl From<PlatformArg> for Platform {
    fn from(value: PlatformArg) -> Self {
        match value {
            PlatformArg::Linux => Self::Linux,
            PlatformArg::Container => Self::Container,
        }
    }
}

#[derive(Parser)]
#[command(
    name = "driveranalyzer",
    about = "Driver-stack analyzer for Linux and containers with a native C collector"
)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Debug, Subcommand)]
enum Command {
    /// List configured analyzers
    Devices {
        #[arg(long)]
        config: Option<PathBuf>,
    },
    /// Driver analyzer
    Analyze(AnalyzeArgs),
    /// Run a YAML analysis scenario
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
struct AnalyzeArgs {
    #[command(subcommand)]
    command: AnalyzeCommand,
}

#[derive(Debug, Args)]
struct CollectArgs {
    #[arg(long, default_value = "mockanalyze")]
    instrument: String,
    #[arg(long)]
    config: Option<PathBuf>,
    #[arg(long, value_enum, default_value_t = OutputFormat::Json)]
    format: OutputFormat,
    #[arg(long)]
    out: Option<PathBuf>,
}

#[derive(Debug, Subcommand)]
enum AnalyzeCommand {
    /// Show collector commands for a platform
    Sources {
        #[arg(long, value_enum, default_value_t = PlatformArg::Linux)]
        platform: PlatformArg,
        #[arg(long)]
        container: Option<String>,
    },
    /// Collect from the local Linux driver stack
    Linux {
        #[arg(long, default_value = "1h")]
        window: String,
        #[arg(long, default_value = "localhost")]
        host: String,
        /// Use the native C collector (requires the `native` Cargo feature)
        #[arg(long)]
        native: bool,
        /// Write collected native events to a replayable dump
        #[arg(long)]
        dump: Option<PathBuf>,
        /// Replay a native event dump instead of collecting live
        #[arg(long)]
        replay: Option<PathBuf>,
        #[arg(long, value_enum, default_value_t = OutputFormat::Json)]
        format: OutputFormat,
        #[arg(long)]
        out: Option<PathBuf>,
    },
    /// Collect from a running container via docker exec
    Container {
        name: String,
        #[arg(long, default_value = "1h")]
        window: String,
        #[arg(long, value_enum, default_value_t = OutputFormat::Json)]
        format: OutputFormat,
        #[arg(long)]
        out: Option<PathBuf>,
    },
    /// Replay a saved evidence bundle
    Files {
        dir: PathBuf,
        #[arg(long, value_enum, default_value_t = PlatformArg::Linux)]
        platform: PlatformArg,
        #[arg(long, default_value = "bundle")]
        host: String,
        #[arg(long, value_enum, default_value_t = OutputFormat::Json)]
        format: OutputFormat,
        #[arg(long)]
        out: Option<PathBuf>,
    },
    /// Collect from the bundled fixture (no host required)
    Demo {
        #[arg(long, value_enum, default_value_t = PlatformArg::Linux)]
        platform: PlatformArg,
        #[arg(long, default_value = "mock-host")]
        host: String,
        #[arg(long, value_enum, default_value_t = OutputFormat::Json)]
        format: OutputFormat,
        #[arg(long)]
        out: Option<PathBuf>,
    },
    /// Full snapshot from a configured analyzer
    Summary {
        #[command(flatten)]
        opts: CollectArgs,
    },
    /// Loaded kernel modules (Linux/container)
    Modules {
        #[command(flatten)]
        opts: CollectArgs,
    },
    /// PCI devices and their bound drivers (Linux)
    Pci {
        #[command(flatten)]
        opts: CollectArgs,
    },
    /// Driver bindings from USB and PCI inventories
    Bindings {
        #[command(flatten)]
        opts: CollectArgs,
    },
    /// Driver-related log records and findings
    Logs {
        #[command(flatten)]
        opts: CollectArgs,
    },
}

#[derive(Clone, Copy, Debug)]
enum AnalyzeView {
    Summary,
    Modules,
    Pci,
    Bindings,
    Logs,
}

fn load_config(path: Option<&Path>) -> Result<LabConfig, LabError> {
    match path {
        Some(p) => LabConfig::from_file(p),
        None => LabConfig::default_config(),
    }
}

fn analyzer_handle(config: &LabConfig, name: &str) -> Result<DriverAnalyzer, LabError> {
    match config.instruments.get(name) {
        Some(InstrumentConfig::Analyze {
            platform,
            window,
            host,
            container,
            native,
        }) => match platform {
            Platform::Linux => {
                DriverAnalyzer::linux_with_native(window.clone(), host.clone(), *native)
            }
            Platform::Container => {
                let name = container.clone().ok_or_else(|| {
                    LabError::Config("container name is required for platform container".into())
                })?;
                DriverAnalyzer::container(name, window.clone())
            }
        },
        Some(InstrumentConfig::MockAnalyze { host }) => Ok(DriverAnalyzer::mock(
            host.clone().unwrap_or_else(|| name.to_string()),
        )),
        Some(InstrumentConfig::AnalyzeFiles {
            dir,
            platform,
            host,
        }) => Ok(DriverAnalyzer::files(
            dir,
            host.clone().unwrap_or_else(|| name.to_string()),
            *platform,
        )),
        None => Err(LabError::Config(format!("unknown instrument '{name}'"))),
    }
}

fn env(command: &str, target: &str, data: Value) -> Envelope<Value> {
    Envelope::ok(command, target, data)
}

fn finding_logs(target: &str, op: &str, findings: &[Finding]) -> Vec<LogEvent> {
    findings
        .iter()
        .take(20)
        .map(|finding| {
            let level = match finding.severity {
                Severity::Error => "error",
                Severity::Warning => "warn",
                Severity::Info => "info",
            };
            LogEvent::new(level, target, op, &finding.message)
        })
        .collect()
}

fn snapshot_envelope(
    analyzer: &DriverAnalyzer,
    command: &str,
    op: &str,
    format: OutputFormat,
    out: Option<PathBuf>,
) -> Result<(Envelope<Value>, OutputFormat, Option<PathBuf>), LabError> {
    let snapshot = analyzer.snapshot()?;
    let host = snapshot.host.clone();
    let logs = finding_logs(&host, op, &snapshot.findings);
    let data = serde_json::to_value(snapshot).map_err(LabError::Json)?;
    Ok((env(command, &host, data).with_logs(logs), format, out))
}

fn analyze_command(
    cmd: AnalyzeArgs,
) -> Result<(Envelope<Value>, OutputFormat, Option<PathBuf>), LabError> {
    match cmd.command {
        AnalyzeCommand::Sources {
            platform,
            container,
        } => {
            let platform = Platform::from(platform);
            let envelope = env(
                "analyze sources",
                "driver-stack",
                json!({
                    "platform": platform,
                    "window": "number followed by m/h/d, e.g. 1h or 24h",
                    "sources": DriverAnalyzer::sources(platform, container.as_deref()),
                    "snapshot_fields": [
                        "host", "platform", "collected_at", "window", "sources",
                        "modules", "bindings", "logs", "findings", "graph"
                    ],
                    "finding_codes": [
                        "source_unavailable", "driver_log_error", "driver_unbound",
                        "module_cycle"
                    ],
                    "evidence_files": [
                        "modules.txt", "lsusb.txt", "lspci.txt", "dmesg.txt"
                    ],
                }),
            );
            Ok((envelope, OutputFormat::Json, None))
        }
        AnalyzeCommand::Linux {
            window,
            host,
            native,
            dump,
            replay,
            format,
            out,
        } => {
            if dump.is_some() && !native && replay.is_none() {
                return Err(LabError::Config("--dump requires --native".into()));
            }
            let analyzer = if native || replay.is_some() {
                DriverAnalyzer::linux_native_with(window, Some(host), replay, dump)?
            } else {
                DriverAnalyzer::linux(window, Some(host))?
            };
            snapshot_envelope(&analyzer, "analyze linux", "analyze_linux", format, out)
        }
        AnalyzeCommand::Container {
            name,
            window,
            format,
            out,
        } => snapshot_envelope(
            &DriverAnalyzer::container(name, window)?,
            "analyze container",
            "analyze_container",
            format,
            out,
        ),
        AnalyzeCommand::Files {
            dir,
            platform,
            host,
            format,
            out,
        } => snapshot_envelope(
            &DriverAnalyzer::files(dir, host, platform.into()),
            "analyze files",
            "analyze_files",
            format,
            out,
        ),
        AnalyzeCommand::Demo {
            platform,
            host,
            format,
            out,
        } => snapshot_envelope(
            &DriverAnalyzer::mock_platform(host, platform.into()),
            "analyze demo",
            "analyze_demo",
            format,
            out,
        ),
        AnalyzeCommand::Summary { opts } => collect(opts, AnalyzeView::Summary),
        AnalyzeCommand::Modules { opts } => collect(opts, AnalyzeView::Modules),
        AnalyzeCommand::Pci { opts } => collect(opts, AnalyzeView::Pci),
        AnalyzeCommand::Bindings { opts } => collect(opts, AnalyzeView::Bindings),
        AnalyzeCommand::Logs { opts } => collect(opts, AnalyzeView::Logs),
    }
}

fn collect(
    opts: CollectArgs,
    view: AnalyzeView,
) -> Result<(Envelope<Value>, OutputFormat, Option<PathBuf>), LabError> {
    let (command, op) = match view {
        AnalyzeView::Summary => ("analyze summary", "analyze_summary"),
        AnalyzeView::Modules => ("analyze modules", "analyze_modules"),
        AnalyzeView::Pci => ("analyze pci", "analyze_pci"),
        AnalyzeView::Bindings => ("analyze bindings", "analyze_bindings"),
        AnalyzeView::Logs => ("analyze logs", "analyze_logs"),
    };
    let cfg = load_config(opts.config.as_deref())?;
    let snapshot = analyzer_handle(&cfg, &opts.instrument)?.snapshot()?;
    let host = snapshot.host.clone();
    let logs = finding_logs(&host, op, &snapshot.findings);
    let data = match view {
        AnalyzeView::Summary => serde_json::to_value(snapshot).map_err(LabError::Json)?,
        AnalyzeView::Modules => json!({
            "host": snapshot.host,
            "count": snapshot.modules.len(),
            "modules": snapshot.modules,
        }),
        AnalyzeView::Pci => {
            let pci = snapshot
                .bindings
                .into_iter()
                .filter(|binding| binding.bus == "pci")
                .collect::<Vec<_>>();
            json!({
                "host": snapshot.host,
                "count": pci.len(),
                "bindings": pci,
            })
        }
        AnalyzeView::Bindings => json!({
            "host": snapshot.host,
            "count": snapshot.bindings.len(),
            "bindings": snapshot.bindings,
        }),
        AnalyzeView::Logs => json!({
            "host": snapshot.host,
            "count": snapshot.logs.len(),
            "logs": snapshot.logs,
            "findings": snapshot.findings,
        }),
    };
    Ok((
        env(command, &host, data).with_logs(logs),
        opts.format,
        opts.out,
    ))
}

fn push_findings(out: &mut Vec<Finding>, items: &[Value]) -> Result<(), LabError> {
    for item in items {
        out.push(serde_json::from_value(item.clone()).map_err(LabError::Json)?);
    }
    Ok(())
}

fn extract_findings(value: &Value) -> Result<Vec<Finding>, LabError> {
    let mut out = Vec::new();
    if let Some(items) = value.get("findings").and_then(Value::as_array) {
        push_findings(&mut out, items)?;
    }
    if let Some(data) = value.get("data") {
        if let Some(items) = data.get("findings").and_then(Value::as_array) {
            push_findings(&mut out, items)?;
        }
        if let Some(steps) = data.get("steps").and_then(Value::as_array) {
            for step in steps {
                if let Some(items) = step
                    .get("data")
                    .and_then(|d| d.get("findings"))
                    .and_then(Value::as_array)
                {
                    push_findings(&mut out, items)?;
                }
            }
        }
    }
    if let Some(steps) = value.get("steps").and_then(Value::as_array) {
        for step in steps {
            if let Some(items) = step
                .get("data")
                .and_then(|d| d.get("findings"))
                .and_then(Value::as_array)
            {
                push_findings(&mut out, items)?;
            }
        }
    }
    Ok(out)
}

fn csv_cell(value: &Value) -> String {
    let text = match value {
        Value::String(s) => s.clone(),
        Value::Null => String::new(),
        other => other.to_string(),
    };
    if text.chars().any(|c| matches!(c, ',' | '"' | '\n')) {
        format!("\"{}\"", text.replace('"', "\"\""))
    } else {
        text
    }
}

fn records_csv(rows: &[Value]) -> Result<String, LabError> {
    let first = rows
        .first()
        .and_then(Value::as_object)
        .ok_or_else(|| LabError::Report("no record objects to export".into()))?;
    let mut headers = first.keys().cloned().collect::<Vec<_>>();
    headers.sort();
    let mut out = headers.join(",");
    out.push('\n');
    for row in rows {
        let object = row
            .as_object()
            .ok_or_else(|| LabError::Report("record is not an object".into()))?;
        let cells = headers
            .iter()
            .map(|key| csv_cell(object.get(key).unwrap_or(&Value::Null)))
            .collect::<Vec<_>>()
            .join(",");
        out.push_str(&cells);
        out.push('\n');
    }
    Ok(out)
}

fn envelope_csv(value: &Value) -> Result<String, LabError> {
    let findings = extract_findings(value)?;
    if !findings.is_empty() {
        return findings_csv(&findings);
    }
    let data = value.get("data").unwrap_or(value);
    for key in ["modules", "bindings", "logs", "sources", "steps"] {
        if let Some(rows) = data.get(key).and_then(Value::as_array) {
            if !rows.is_empty() {
                return records_csv(rows);
            }
        }
    }
    if let Some(rows) = data.as_array() {
        if !rows.is_empty() {
            return records_csv(rows);
        }
    }
    Err(LabError::Report(
        "no tabular data found for CSV output".into(),
    ))
}

fn emit(
    envelope: &Envelope<Value>,
    format: OutputFormat,
    out: Option<&Path>,
) -> Result<(), LabError> {
    let value = serde_json::to_value(envelope).map_err(LabError::Json)?;
    let text = match format {
        OutputFormat::Yaml => envelope.to_yaml()?,
        OutputFormat::Csv => envelope_csv(&value)?,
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

fn run(cli: Cli) -> Result<(), LabError> {
    match cli.command {
        Command::Devices { config } => {
            let cfg = load_config(config.as_deref())?;
            let mut names = cfg.instruments.keys().cloned().collect::<Vec<_>>();
            names.sort();
            let list = names
                .into_iter()
                .map(|name| {
                    let kind = match cfg.instruments.get(&name) {
                        Some(InstrumentConfig::Analyze { .. }) => "analyze",
                        Some(InstrumentConfig::MockAnalyze { .. }) => "mock_analyze",
                        Some(InstrumentConfig::AnalyzeFiles { .. }) => "analyze_files",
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
        Command::Analyze(args) => {
            let (result, format, out) = analyze_command(args)?;
            emit(&result, format, out.as_deref())
        }
        Command::Run {
            scenario,
            config,
            format,
            out,
        } => {
            let scenario = Scenario::from_file(&scenario)?;
            let cfg = load_config(config.as_deref())?;
            let result = LabRunner::new(cfg).run(&scenario)?;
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
                ReportFormat::Md => markdown_from_value("driveranalyzer report", &value)?,
                ReportFormat::Csv => envelope_csv(&value)?,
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
    if let Err(e) = run(cli) {
        println!("{}", error_envelope("driveranalyzer", &e.to_string()));
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_analyze_summary() {
        let cli = Cli::try_parse_from(["driveranalyzer", "analyze", "summary", "--format", "csv"])
            .unwrap();
        match cli.command {
            Command::Analyze(args) => match args.command {
                AnalyzeCommand::Summary { opts } => {
                    assert_eq!(opts.instrument, "mockanalyze");
                    assert!(matches!(opts.format, OutputFormat::Csv));
                }
                other => panic!("unexpected analyze command: {other:?}"),
            },
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn parses_container_command() {
        let cli = Cli::try_parse_from([
            "driveranalyzer",
            "analyze",
            "container",
            "lab-runner",
            "--window",
            "24h",
        ])
        .unwrap();
        match cli.command {
            Command::Analyze(args) => match args.command {
                AnalyzeCommand::Container { name, window, .. } => {
                    assert_eq!(name, "lab-runner");
                    assert_eq!(window, "24h");
                }
                other => panic!("unexpected analyze command: {other:?}"),
            },
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn parses_linux_native_flag() {
        let cli = Cli::try_parse_from([
            "driveranalyzer",
            "analyze",
            "linux",
            "--native",
            "--window",
            "24h",
        ])
        .unwrap();
        match cli.command {
            Command::Analyze(args) => match args.command {
                AnalyzeCommand::Linux { native, window, .. } => {
                    assert!(native);
                    assert_eq!(window, "24h");
                }
                other => panic!("unexpected analyze command: {other:?}"),
            },
            other => panic!("unexpected command: {other:?}"),
        }
    }

    #[test]
    fn extracts_findings_from_envelope() {
        let value = json!({
            "data": {
                "findings": [
                    {"severity": "error", "code": "driver_log_error", "target": "usb", "message": "failed"}
                ]
            }
        });
        let findings = extract_findings(&value).unwrap();
        assert_eq!(findings.len(), 1);
        assert_eq!(findings[0].code, "driver_log_error");
    }

    #[test]
    fn csv_falls_back_to_records() {
        let value = json!({
            "data": { "bindings": [
                {"class": "usb", "driver": "xhci_hcd", "object": "Bus 001"}
            ] }
        });
        let csv = envelope_csv(&value).unwrap();
        assert!(csv.starts_with("class,driver,object\n"));
    }
}
