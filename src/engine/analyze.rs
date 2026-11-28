use std::collections::BTreeMap;
use std::fs;
use std::path::PathBuf;
use std::process::Command;
use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use serde_json::Value;

use crate::engine::error::LabError;

fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

const KEXT_COMMAND: &str = "kextstat -kl";
const IOREG_COMMAND: &str = "ioreg -p IOUSB -l -w0";
const LOG_PREDICATE: &str =
    "eventMessage CONTAINS[c] \"driver\" OR eventMessage CONTAINS[c] \"kext\" OR eventMessage CONTAINS[c] \"USB\"";
const LSMOD_COMMAND: &str = "lsmod";
const LSUSB_COMMAND: &str = "lsusb";
const DMESG_COMMAND: &str = "dmesg -T";

const KEXTSTAT_MOCK: &str = r#"Index Refs Address            Size       Wired      Name (Version) UUID <Linked Against>
   42    1 0xffffff7f81000000 0x10000    0x10000    com.apple.driver.usb.IOUSBHostHIDDevice (1.0.0) 1111 <com.apple.iokit.IOUSBHostFamily>
   43    0 0xffffff7f81010000 0x8000     0x8000     com.example.driver.ScopeBridge (2.3.1) 2222 <com.apple.iokit.IOUSBHostFamily>
   44    2 0xffffff7f81020000 0x4000     0x4000     com.apple.iokit.IOUSBHostFamily (1.12.0) 3333 <com.apple.kpi.iokit>
"#;

const IOREG_MOCK: &str = r#"+-o AppleUSBXHCI@00000000  <class AppleUSBXHCI, id 0x100000123, registered, matched, active>
  "IOClass" = "AppleUSBXHCI"
  "IOMatchCategory" = "AppleUSBXHCI"
+-o USB3.0 Hub@01200000  <class IOUSBHostHub, id 0x100000456, registered, matched, active>
  "IOClass" = "IOUSBHostHub"
  "idVendor" = 0x05ac (2222)
+-o ScopeBridge@01300000  <class IOUSBHostDevice, id 0x100000789, registered, matched, active>
  "IOClass" = "IOUSBHostDevice"
  "idVendor" = 0x1234 (4660)
  "idProduct" = 0x5678 (22136)
  "USB Product Name" = "ScopeBridge"
  "IOClass" = "com.example.driver.ScopeBridge"
"#;

const LOG_MOCK: &str = r#"[
  {"timestamp":"2026-11-28 10:12:00.123456+0100","process":"kernel","subsystem":"com.apple.driver.usb","category":"Driver","eventMessage":"IOUSBHostDevice driver failed to match"},
  {"timestamp":"2026-11-28 10:12:03.900000+0100","process":"ScopeBridgeAgent","subsystem":"com.example.driver.ScopeBridge","category":"default","eventMessage":"device disconnected unexpectedly"},
  {"timestamp":"2026-11-28 10:13:11.000000+0100","process":"kernel","subsystem":"com.apple.iokit.IOUSBHostFamily","category":"default","eventMessage":"link established"}
]"#;

const LSMOD_MOCK: &str = r#"Module                  Size  Used by
usbcore               356352  1 xhci_hcd
xhci_hcd              278528  0
i2c_i801               24576  0
"#;

const LSUSB_MOCK: &str = r#"Bus 001 Device 001: ID 1d6b:0002 Linux Foundation 2.0 root hub
Bus 001 Device 003: ID 1234:5678 ScopeBridge Lab Interface
"#;

const DMESG_MOCK: &str = r#"[Mon Nov 28 10:12:00 2026] usb 1-1: driver failed to bind
[Mon Nov 28 10:12:05 2026] usb 1-1: new device detected
"#;

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Platform {
    MacOS,
    Linux,
    Container,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SourceKey {
    Kexts,
    IoRegistry,
    UnifiedLog,
    Modules,
    UsbDevices,
    KernelLog,
}

impl SourceKey {
    fn label(self) -> &'static str {
        match self {
            Self::Kexts => "kextstat",
            Self::IoRegistry => "ioreg",
            Self::UnifiedLog => "unified_log",
            Self::Modules => "lsmod",
            Self::UsbDevices => "lsusb",
            Self::KernelLog => "kernel_log",
        }
    }

    fn command(self, window: &str, platform: Platform, container: Option<&str>) -> String {
        match self {
            Self::Kexts => KEXT_COMMAND.to_string(),
            Self::IoRegistry => IOREG_COMMAND.to_string(),
            Self::UnifiedLog => {
                format!("log show --style json --last {window} --predicate '{LOG_PREDICATE}'")
            }
            Self::Modules => match platform {
                Platform::Container => format!(
                    "docker exec {} cat /proc/modules",
                    container.unwrap_or("<container>")
                ),
                _ => LSMOD_COMMAND.to_string(),
            },
            Self::UsbDevices => match platform {
                Platform::Container => format!(
                    "docker exec {} cat /proc/bus/usb/devices",
                    container.unwrap_or("<container>")
                ),
                _ => LSUSB_COMMAND.to_string(),
            },
            Self::KernelLog => match platform {
                Platform::Container => format!(
                    "docker exec {} dmesg -T",
                    container.unwrap_or("<container>")
                ),
                _ => DMESG_COMMAND.to_string(),
            },
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct SourceStatus {
    pub name: String,
    pub command: String,
    pub ok: bool,
    pub records: usize,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct KextInfo {
    pub name: String,
    pub version: String,
    pub refs: u32,
    pub index: u32,
    pub linked_against: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ModuleInfo {
    pub name: String,
    pub size: u64,
    pub refs: u32,
    pub used_by: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct DriverBinding {
    pub object: String,
    pub class: String,
    pub driver: String,
    pub vendor_id: Option<String>,
    pub product_id: Option<String>,
    pub product_name: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LogRecord {
    pub timestamp: String,
    pub process: String,
    pub subsystem: String,
    pub category: String,
    pub message: String,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Severity {
    Info,
    Warning,
    Error,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Finding {
    pub severity: Severity,
    pub code: String,
    pub target: String,
    pub message: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct DriverSnapshot {
    pub host: String,
    pub platform: Platform,
    pub collected_at: u64,
    pub window: String,
    pub sources: Vec<SourceStatus>,
    pub kexts: Vec<KextInfo>,
    pub modules: Vec<ModuleInfo>,
    pub bindings: Vec<DriverBinding>,
    pub logs: Vec<LogRecord>,
    pub findings: Vec<Finding>,
}

pub trait DriverSource: Send + std::fmt::Debug {
    fn host(&self) -> &str;
    fn run(&self, key: SourceKey, window: &str) -> Result<String, LabError>;
}

fn execute(program: &str, args: &[&str]) -> Result<String, LabError> {
    let output = Command::new(program)
        .args(args)
        .output()
        .map_err(|e| LabError::Analyze(format!("{program}: {e}")))?;
    if !output.status.success() {
        return Err(LabError::Analyze(format!(
            "{program} exited with {}",
            output.status
        )));
    }
    Ok(String::from_utf8_lossy(&output.stdout).into_owned())
}

#[derive(Debug)]
struct MacSource {
    host: String,
}

impl DriverSource for MacSource {
    fn host(&self) -> &str {
        &self.host
    }

    fn run(&self, key: SourceKey, window: &str) -> Result<String, LabError> {
        match key {
            SourceKey::Kexts => execute("kextstat", &["-kl"]),
            SourceKey::IoRegistry => execute("ioreg", &["-p", "IOUSB", "-l", "-w0"]),
            SourceKey::UnifiedLog => execute(
                "log",
                &[
                    "show",
                    "--style",
                    "json",
                    "--last",
                    window,
                    "--predicate",
                    LOG_PREDICATE,
                ],
            ),
            _ => Err(LabError::Analyze("source is not a macOS source".into())),
        }
    }
}

#[derive(Debug)]
struct LinuxSource {
    host: String,
}

impl DriverSource for LinuxSource {
    fn host(&self) -> &str {
        &self.host
    }

    fn run(&self, key: SourceKey, _window: &str) -> Result<String, LabError> {
        match key {
            SourceKey::Modules => execute("lsmod", &[]),
            SourceKey::UsbDevices => execute("lsusb", &[]),
            SourceKey::KernelLog => execute("dmesg", &["-T"]),
            _ => Err(LabError::Analyze("source is not a Linux source".into())),
        }
    }
}

#[derive(Debug)]
struct ContainerSource {
    name: String,
}

impl DriverSource for ContainerSource {
    fn host(&self) -> &str {
        &self.name
    }

    fn run(&self, key: SourceKey, _window: &str) -> Result<String, LabError> {
        let inner: &[&str] = match key {
            SourceKey::Modules => &["cat", "/proc/modules"],
            SourceKey::UsbDevices => &["cat", "/proc/bus/usb/devices"],
            SourceKey::KernelLog => &["dmesg", "-T"],
            _ => return Err(LabError::Analyze("source is not a container source".into())),
        };
        let mut args = vec!["exec", self.name.as_str()];
        args.extend_from_slice(inner);
        execute("docker", &args)
    }
}

#[derive(Debug)]
struct MockSource {
    host: String,
}

impl DriverSource for MockSource {
    fn host(&self) -> &str {
        &self.host
    }

    fn run(&self, key: SourceKey, _window: &str) -> Result<String, LabError> {
        let text = match key {
            SourceKey::Kexts => KEXTSTAT_MOCK,
            SourceKey::IoRegistry => IOREG_MOCK,
            SourceKey::UnifiedLog => LOG_MOCK,
            SourceKey::Modules => LSMOD_MOCK,
            SourceKey::UsbDevices => LSUSB_MOCK,
            SourceKey::KernelLog => DMESG_MOCK,
        };
        Ok(text.to_string())
    }
}

#[derive(Debug)]
struct FileSource {
    host: String,
    dir: PathBuf,
}

impl DriverSource for FileSource {
    fn host(&self) -> &str {
        &self.host
    }

    fn run(&self, key: SourceKey, _window: &str) -> Result<String, LabError> {
        let file = match key {
            SourceKey::Kexts => "kextstat.txt",
            SourceKey::IoRegistry => "ioreg.txt",
            SourceKey::UnifiedLog => "unified_log.json",
            SourceKey::Modules => "modules.txt",
            SourceKey::UsbDevices => "lsusb.txt",
            SourceKey::KernelLog => "dmesg.txt",
        };
        let path = self.dir.join(file);
        fs::read_to_string(&path).map_err(|e| LabError::Analyze(format!("{}: {e}", path.display())))
    }
}

#[derive(Debug)]
pub struct DriverAnalyzer {
    source: Box<dyn DriverSource>,
    platform: Platform,
    window: String,
    container: Option<String>,
}

/// Kept for callers that only analyze the local MacBook.
pub type MacAnalyzer = DriverAnalyzer;

impl DriverAnalyzer {
    pub fn local(window: impl Into<String>, host: Option<String>) -> Result<Self, LabError> {
        let window = validate_window(window.into())?;
        Ok(Self {
            source: Box::new(MacSource {
                host: host.unwrap_or_else(|| "localhost".to_string()),
            }),
            platform: Platform::MacOS,
            window,
            container: None,
        })
    }

    pub fn linux(window: impl Into<String>, host: Option<String>) -> Result<Self, LabError> {
        let window = validate_window(window.into())?;
        Ok(Self {
            source: Box::new(LinuxSource {
                host: host.unwrap_or_else(|| "localhost".to_string()),
            }),
            platform: Platform::Linux,
            window,
            container: None,
        })
    }

    pub fn container(name: impl Into<String>, window: impl Into<String>) -> Result<Self, LabError> {
        let name = name.into();
        if name.trim().is_empty() {
            return Err(LabError::Analyze("container name is required".into()));
        }
        Ok(Self {
            source: Box::new(ContainerSource { name: name.clone() }),
            platform: Platform::Container,
            window: validate_window(window.into())?,
            container: Some(name),
        })
    }

    pub fn mock(host: impl Into<String>) -> Self {
        Self {
            source: Box::new(MockSource { host: host.into() }),
            platform: Platform::MacOS,
            window: "1h".to_string(),
            container: None,
        }
    }

    pub fn mock_platform(host: impl Into<String>, platform: Platform) -> Self {
        Self {
            source: Box::new(MockSource { host: host.into() }),
            platform,
            window: "1h".to_string(),
            container: None,
        }
    }

    pub fn files(dir: impl Into<PathBuf>, host: impl Into<String>, platform: Platform) -> Self {
        Self {
            source: Box::new(FileSource {
                host: host.into(),
                dir: dir.into(),
            }),
            platform,
            window: "1h".to_string(),
            container: None,
        }
    }

    pub fn host(&self) -> &str {
        self.source.host()
    }

    pub fn window(&self) -> &str {
        &self.window
    }

    pub fn platform(&self) -> Platform {
        self.platform
    }

    pub fn sources(platform: Platform, container: Option<&str>) -> Vec<SourceStatus> {
        let keys: &[SourceKey] = match platform {
            Platform::MacOS => &[
                SourceKey::Kexts,
                SourceKey::IoRegistry,
                SourceKey::UnifiedLog,
            ],
            Platform::Linux | Platform::Container => &[
                SourceKey::Modules,
                SourceKey::UsbDevices,
                SourceKey::KernelLog,
            ],
        };
        keys.iter()
            .map(|key| SourceStatus {
                name: key.label().to_string(),
                command: key.command("1h", platform, container),
                ok: true,
                records: 0,
                error: None,
            })
            .collect()
    }

    pub fn snapshot(&self) -> Result<DriverSnapshot, LabError> {
        let keys: &[SourceKey] = match self.platform {
            Platform::MacOS => &[
                SourceKey::Kexts,
                SourceKey::IoRegistry,
                SourceKey::UnifiedLog,
            ],
            Platform::Linux | Platform::Container => &[
                SourceKey::Modules,
                SourceKey::UsbDevices,
                SourceKey::KernelLog,
            ],
        };
        let mut kexts = Vec::new();
        let mut modules = Vec::new();
        let mut bindings = Vec::new();
        let mut logs = Vec::new();
        let mut sources = Vec::new();

        for &key in keys {
            let command = key.command(&self.window, self.platform, self.container.as_deref());
            match self.source.run(key, &self.window) {
                Ok(text) => {
                    let records = match key {
                        SourceKey::Kexts => {
                            kexts = parse_kextstat(&text);
                            kexts.len()
                        }
                        SourceKey::IoRegistry => {
                            bindings = bindings_from_ioreg(&parse_ioreg(&text));
                            bindings.len()
                        }
                        SourceKey::UnifiedLog => {
                            logs = parse_unified_log(&text);
                            logs.len()
                        }
                        SourceKey::Modules => {
                            modules = parse_modules(&text);
                            modules.len()
                        }
                        SourceKey::UsbDevices => {
                            bindings = bindings_from_lsusb(&text);
                            bindings.len()
                        }
                        SourceKey::KernelLog => {
                            logs = parse_dmesg(&text);
                            logs.len()
                        }
                    };
                    sources.push(SourceStatus {
                        name: key.label().to_string(),
                        command,
                        ok: true,
                        records,
                        error: None,
                    });
                }
                Err(e) => sources.push(SourceStatus {
                    name: key.label().to_string(),
                    command,
                    ok: false,
                    records: 0,
                    error: Some(e.to_string()),
                }),
            }
        }

        let mut findings = Vec::new();
        for source in sources.iter().filter(|s| !s.ok) {
            findings.push(Finding {
                severity: Severity::Warning,
                code: "source_unavailable".to_string(),
                target: source.name.clone(),
                message: source
                    .error
                    .clone()
                    .unwrap_or_else(|| "source failed".into()),
            });
        }
        for record in &logs {
            if is_error_message(&record.message) {
                let target = if record.subsystem.is_empty() {
                    record.process.clone()
                } else {
                    record.subsystem.clone()
                };
                findings.push(Finding {
                    severity: Severity::Error,
                    code: "driver_log_error".to_string(),
                    target,
                    message: record.message.clone(),
                });
            }
        }
        for binding in &bindings {
            if binding.driver == "unknown" {
                findings.push(Finding {
                    severity: Severity::Warning,
                    code: "driver_unbound".to_string(),
                    target: binding.object.clone(),
                    message: format!("no driver class reported for {}", binding.object),
                });
            }
        }

        Ok(DriverSnapshot {
            host: self.host().to_string(),
            platform: self.platform,
            collected_at: now(),
            window: self.window.clone(),
            sources,
            kexts,
            modules,
            bindings,
            logs,
            findings,
        })
    }
}

fn validate_window(window: impl Into<String>) -> Result<String, LabError> {
    let window = window.into();
    if !window.is_ascii() || window.len() < 2 {
        return Err(LabError::Analyze(format!(
            "invalid log window '{window}': use a number followed by m, h, or d (e.g. 1h)"
        )));
    }
    let (digits, unit) = window.split_at(window.len() - 1);
    if digits.is_empty()
        || !digits.bytes().all(|b| b.is_ascii_digit())
        || !matches!(unit, "m" | "h" | "d")
    {
        return Err(LabError::Analyze(format!(
            "invalid log window '{window}': use a number followed by m, h, or d (e.g. 1h)"
        )));
    }
    Ok(window)
}

fn is_error_message(message: &str) -> bool {
    let lower = message.to_ascii_lowercase();
    ["failed", "error", "timeout", "disconnect", "panic"]
        .iter()
        .any(|k| lower.contains(k))
}

fn parse_kextstat(text: &str) -> Vec<KextInfo> {
    text.lines()
        .skip(1)
        .filter_map(|line| {
            let t = line.split_whitespace().collect::<Vec<_>>();
            if t.len() < 9 {
                return None;
            }
            let linked_line = t[8..].join(" ");
            let linked_against = linked_line
                .split_once('<')
                .and_then(|(_, tail)| tail.split_once('>'))
                .map(|(body, _)| body.split_whitespace().map(str::to_string).collect())
                .unwrap_or_default();
            Some(KextInfo {
                index: t[0].parse().ok()?,
                refs: t[1].parse().ok()?,
                name: t[5].to_string(),
                version: t[6].trim_matches(|c| c == '(' || c == ')').to_string(),
                linked_against,
            })
        })
        .collect()
}

#[derive(Debug)]
struct IoObject {
    name: String,
    class: String,
    properties: BTreeMap<String, String>,
}

fn parse_ioreg(text: &str) -> Vec<IoObject> {
    let mut objects = Vec::new();
    let mut current: Option<IoObject> = None;
    for line in text.lines() {
        let trimmed = line.trim_start();
        let candidate = trimmed.trim_start_matches('|').trim_start();
        let header = candidate
            .strip_prefix("+-o ")
            .or_else(|| candidate.strip_prefix("|-o "));
        if let Some(rest) = header {
            if let Some(object) = current.take() {
                objects.push(object);
            }
            let name = rest.split("  <").next().unwrap_or(rest).trim().to_string();
            let class = rest
                .split_once("class ")
                .and_then(|(_, tail)| tail.split_once(','))
                .map(|(class, _)| class.trim().to_string())
                .unwrap_or_else(|| "Unknown".to_string());
            current = Some(IoObject {
                name,
                class,
                properties: BTreeMap::new(),
            });
            continue;
        }
        if let Some(object) = current.as_mut() {
            if let Some((key, value)) = parse_property(candidate) {
                object.properties.insert(key, value);
            }
        }
    }
    if let Some(object) = current {
        objects.push(object);
    }
    objects
}

fn parse_property(line: &str) -> Option<(String, String)> {
    let (key, value) = line.split_once(" = ")?;
    let key = key.trim().trim_matches('"');
    if key.is_empty() {
        return None;
    }
    let value = value.trim().trim_matches('"');
    Some((key.to_string(), value.to_string()))
}

fn bindings_from_ioreg(objects: &[IoObject]) -> Vec<DriverBinding> {
    objects
        .iter()
        .filter(|object| object.class != "IORegistryEntry")
        .map(|object| DriverBinding {
            object: object.name.clone(),
            class: object.class.clone(),
            driver: object
                .properties
                .get("IOClass")
                .cloned()
                .unwrap_or_else(|| "unknown".to_string()),
            vendor_id: object.properties.get("idVendor").cloned(),
            product_id: object.properties.get("idProduct").cloned(),
            product_name: object.properties.get("USB Product Name").cloned(),
        })
        .collect()
}

fn parse_modules(text: &str) -> Vec<ModuleInfo> {
    text.lines()
        .filter_map(|line| {
            let t = line.split_whitespace().collect::<Vec<_>>();
            if t.len() < 3 || t[0] == "Module" {
                return None;
            }
            Some(ModuleInfo {
                name: t[0].to_string(),
                size: t[1].parse().ok()?,
                refs: t[2].parse().ok()?,
                used_by: t[3..]
                    .iter()
                    .filter(|s| !matches!(**s, "-" | "Live") && !s.starts_with("0x"))
                    .map(|s| s.to_string())
                    .collect(),
            })
        })
        .collect()
}

fn bindings_from_lsusb(text: &str) -> Vec<DriverBinding> {
    text.lines()
        .filter_map(|line| {
            let id = line.split_once("ID ")?.1.split_whitespace().next()?;
            let (vendor_id, product_id) = id.split_once(':')?;
            let product_name = line
                .split_once("ID ")?
                .1
                .split_once(' ')
                .map(|(_, tail)| tail);
            Some(DriverBinding {
                object: line.trim().to_string(),
                class: "usb".to_string(),
                driver: "not reported".to_string(),
                vendor_id: Some(vendor_id.to_string()),
                product_id: Some(product_id.to_string()),
                product_name: product_name.map(|name| name.trim().to_string()),
            })
        })
        .collect()
}

fn parse_unified_log(text: &str) -> Vec<LogRecord> {
    if let Ok(Value::Array(items)) = serde_json::from_str::<Value>(text) {
        return items.iter().filter_map(record_from_value).collect();
    }
    text.lines()
        .filter_map(|line| serde_json::from_str::<Value>(line).ok())
        .filter_map(|value| record_from_value(&value))
        .collect()
}

fn record_from_value(value: &Value) -> Option<LogRecord> {
    let str_field = |key: &str| -> String {
        value
            .get(key)
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_string()
    };
    let message = str_field("eventMessage");
    if message.is_empty() {
        return None;
    }
    Some(LogRecord {
        timestamp: str_field("timestamp"),
        process: str_field("process"),
        subsystem: str_field("subsystem"),
        category: str_field("category"),
        message,
    })
}

fn parse_dmesg(text: &str) -> Vec<LogRecord> {
    text.lines()
        .filter_map(|line| {
            let (timestamp, message) = match line.trim().strip_prefix('[') {
                Some(rest) => rest
                    .split_once(']')
                    .map(|(ts, msg)| (ts.to_string(), msg.trim().to_string()))?,
                None => (String::new(), line.trim().to_string()),
            };
            if message.is_empty() {
                return None;
            }
            Some(LogRecord {
                timestamp,
                process: "kernel".to_string(),
                subsystem: "kernel".to_string(),
                category: "dmesg".to_string(),
                message,
            })
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_mock_kextstat() {
        let kexts = parse_kextstat(KEXTSTAT_MOCK);
        assert_eq!(kexts.len(), 3);
        assert_eq!(kexts[1].name, "com.example.driver.ScopeBridge");
        assert_eq!(kexts[1].version, "2.3.1");
        assert_eq!(kexts[1].refs, 0);
        assert_eq!(kexts[1].linked_against.len(), 1);
    }

    #[test]
    fn parse_kextstat_ignores_short_rows() {
        let text =
            "Index Refs Address Size Wired Name (Version) <Linked Against>\n1 0 0xff 1 2 short";
        assert!(parse_kextstat(text).is_empty());
    }

    #[test]
    fn parses_mock_ioreg_bindings() {
        let objects = parse_ioreg(IOREG_MOCK);
        assert_eq!(objects.len(), 3);
        let bindings = bindings_from_ioreg(&objects);
        assert_eq!(bindings[0].class, "AppleUSBXHCI");
        assert_eq!(bindings[2].vendor_id.as_deref(), Some("0x1234 (4660)"));
        assert_eq!(bindings[2].product_name.as_deref(), Some("ScopeBridge"));
        assert_eq!(bindings[2].driver, "com.example.driver.ScopeBridge");
    }

    #[test]
    fn parses_mock_unified_log() {
        let records = parse_unified_log(LOG_MOCK);
        assert_eq!(records.len(), 3);
        assert_eq!(records[0].subsystem, "com.apple.driver.usb");
        assert!(is_error_message(&records[0].message));
        assert!(!is_error_message(&records[2].message));
    }

    #[test]
    fn parses_linux_module_and_usb_inventory() {
        let modules = parse_modules(LSMOD_MOCK);
        assert_eq!(modules.len(), 3);
        assert_eq!(modules[0].name, "usbcore");
        assert_eq!(modules[0].refs, 1);
        assert_eq!(modules[0].used_by, vec!["xhci_hcd"]);

        let bindings = bindings_from_lsusb(LSUSB_MOCK);
        assert_eq!(bindings.len(), 2);
        assert_eq!(bindings[1].vendor_id.as_deref(), Some("1234"));
        assert_eq!(bindings[1].product_id.as_deref(), Some("5678"));
        assert_eq!(
            bindings[1].product_name.as_deref(),
            Some("ScopeBridge Lab Interface")
        );
    }

    #[test]
    fn parses_dmesg_and_flags_errors() {
        let records = parse_dmesg(DMESG_MOCK);
        assert_eq!(records.len(), 2);
        assert!(records[0].timestamp.starts_with("Mon Nov 28"));
        assert!(is_error_message(&records[0].message));
        assert!(!is_error_message(&records[1].message));
    }

    #[test]
    fn mock_snapshot_collects_all_sources() {
        let snapshot = DriverAnalyzer::mock("macbook-mock").snapshot().unwrap();
        assert_eq!(snapshot.host, "macbook-mock");
        assert_eq!(snapshot.platform, Platform::MacOS);
        assert!(snapshot.sources.iter().all(|s| s.ok));
        assert_eq!(snapshot.kexts.len(), 3);
        assert_eq!(snapshot.bindings.len(), 3);
        assert_eq!(snapshot.logs.len(), 3);
        assert!(snapshot
            .findings
            .iter()
            .any(|f| f.code == "driver_log_error"));
    }

    #[test]
    fn mock_linux_snapshot_uses_linux_sources() {
        let analyzer = DriverAnalyzer::mock_platform("lab-host", Platform::Linux);
        let snapshot = analyzer.snapshot().unwrap();
        assert_eq!(snapshot.platform, Platform::Linux);
        assert!(snapshot.kexts.is_empty());
        assert_eq!(snapshot.modules.len(), 3);
        assert_eq!(snapshot.bindings.len(), 2);
        assert_eq!(snapshot.logs.len(), 2);
        assert!(snapshot
            .findings
            .iter()
            .any(|f| f.code == "driver_log_error"));
    }

    #[test]
    fn container_commands_use_docker_exec() {
        let command = SourceKey::Modules.command("1h", Platform::Container, Some("lab-runner"));
        assert_eq!(command, "docker exec lab-runner cat /proc/modules");
    }

    #[test]
    fn reads_evidence_bundle() {
        let dir = std::env::temp_dir().join("driveranalyzer-evidence-test");
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("kextstat.txt"), KEXTSTAT_MOCK).unwrap();
        fs::write(dir.join("ioreg.txt"), IOREG_MOCK).unwrap();
        fs::write(dir.join("unified_log.json"), LOG_MOCK).unwrap();
        fs::write(dir.join("modules.txt"), LSMOD_MOCK).unwrap();
        fs::write(dir.join("lsusb.txt"), LSUSB_MOCK).unwrap();
        fs::write(dir.join("dmesg.txt"), DMESG_MOCK).unwrap();

        let mac = DriverAnalyzer::files(&dir, "bundle", Platform::MacOS)
            .snapshot()
            .unwrap();
        assert_eq!(mac.kexts.len(), 3);
        assert_eq!(mac.bindings.len(), 3);

        let linux = DriverAnalyzer::files(&dir, "bundle", Platform::Linux)
            .snapshot()
            .unwrap();
        assert_eq!(linux.modules.len(), 3);
        assert_eq!(linux.bindings.len(), 2);

        fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn rejects_invalid_window() {
        assert!(DriverAnalyzer::local("1h", None).is_ok());
        assert!(DriverAnalyzer::linux("24h", None).is_ok());
        assert!(DriverAnalyzer::local("--last;rm", None).is_err());
        assert!(DriverAnalyzer::linux("abc", None).is_err());
        assert!(DriverAnalyzer::container("", "1h").is_err());
    }
}
