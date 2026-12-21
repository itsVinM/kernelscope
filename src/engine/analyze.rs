use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::PathBuf;
use std::process::Command;
use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};

use crate::engine::error::LabError;
#[cfg(feature = "native")]
use crate::engine::native;

fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

const LSMOD_COMMAND: &str = "lsmod";
const LSUSB_COMMAND: &str = "lsusb";
const LSPCI_COMMAND: &str = "lspci -Dnnk";
const DMESG_COMMAND: &str = "dmesg -T";

const LSMOD_MOCK: &str = r#"Module                  Size  Used by
usbcore               356352  1 xhci_hcd
xhci_hcd              278528  0
i2c_i801               24576  0
"#;

const LSUSB_MOCK: &str = r#"Bus 001 Device 001: ID 1d6b:0002 Linux Foundation 2.0 root hub
Bus 001 Device 003: ID 1234:5678 ScopeBridge Lab Interface
"#;

const LSPCI_MOCK: &str = r#"0000:00:14.0 USB controller [0c03]: Intel Corporation Sunrise Point-LP USB 3.0 xHCI Controller [8086:9ded]
	Kernel driver in use: xhci_hcd
0000:00:1f.6 Ethernet controller [0200]: Intel Corporation Ethernet Connection I219-V [8086:1570]
	Kernel driver in use: e1000e
0000:01:00.0 VGA compatible controller [0300]: NVIDIA Corporation TU117M [10de:1f91]
"#;

const DMESG_MOCK: &str = r#"[Mon Nov 28 10:12:00 2026] usb 1-1: driver failed to bind
[Mon Nov 28 10:12:05 2026] usb 1-1: new device detected
"#;

#[cfg(test)]
const USB_DEVICES_PROC_MOCK: &str = r#"T:  Bus=01 Lev=01 Prnt=01 Port=00 Cnt=01 Dev#=  3 Spd=480  MxCh= 0
D:  Ver= 2.00 Cls=00(>ifc ) Sub=00 Prot=00 MxPS=64 #Cfgs=  1
P:  Vendor=1234 ProdID=5678 Rev= 1.00
S:  Manufacturer=ScopeBridge
S:  Product=ScopeBridge Lab Interface
"#;

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Platform {
    Linux,
    Container,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SourceKey {
    Modules,
    UsbDevices,
    PciDevices,
    KernelLog,
}

impl SourceKey {
    fn label(self) -> &'static str {
        match self {
            Self::Modules => "lsmod",
            Self::UsbDevices => "lsusb",
            Self::PciDevices => "lspci",
            Self::KernelLog => "kernel_log",
        }
    }

    fn command(self, _window: &str, platform: Platform, container: Option<&str>) -> String {
        match self {
            Self::Modules => match platform {
                Platform::Container => format!(
                    "docker exec {} cat /proc/modules",
                    container.unwrap_or("<container>")
                ),
                Platform::Linux => LSMOD_COMMAND.to_string(),
            },
            Self::UsbDevices => match platform {
                Platform::Container => format!(
                    "docker exec {} cat /proc/bus/usb/devices",
                    container.unwrap_or("<container>")
                ),
                Platform::Linux => LSUSB_COMMAND.to_string(),
            },
            Self::PciDevices => LSPCI_COMMAND.to_string(),
            Self::KernelLog => match platform {
                Platform::Container => format!(
                    "docker exec {} dmesg -T",
                    container.unwrap_or("<container>")
                ),
                Platform::Linux => DMESG_COMMAND.to_string(),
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
pub struct ModuleInfo {
    pub name: String,
    pub size: u64,
    pub refs: u32,
    pub used_by: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct DriverBinding {
    pub object: String,
    pub bus: String,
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

/// Typed node in the correlated driver-stack graph.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Ord, PartialOrd)]
#[serde(rename_all = "snake_case")]
pub enum NodeKind {
    Module,
    UsbDevice,
    PciDevice,
    Driver,
    Subsystem,
    Kernel,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Ord, PartialOrd)]
#[serde(rename_all = "snake_case")]
pub enum EdgeKind {
    Binds,
    DependsOn,
    Mentions,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct GraphNode {
    pub id: String,
    pub kind: NodeKind,
    pub label: String,
    #[serde(skip_serializing_if = "BTreeMap::is_empty")]
    pub attrs: BTreeMap<String, String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct GraphEdge {
    pub from: String,
    pub to: String,
    pub kind: EdgeKind,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct DriverGraph {
    pub nodes: Vec<GraphNode>,
    pub edges: Vec<GraphEdge>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct DriverSnapshot {
    pub host: String,
    pub platform: Platform,
    pub collected_at: u64,
    pub window: String,
    pub sources: Vec<SourceStatus>,
    pub modules: Vec<ModuleInfo>,
    pub bindings: Vec<DriverBinding>,
    pub logs: Vec<LogRecord>,
    pub findings: Vec<Finding>,
    pub graph: DriverGraph,
}

/// Typed payload returned by a source. The shell-out, bundle, mock, and
/// native C backends all converge on these records, so the engine never
/// needs to know how a source was collected.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Collected {
    Modules(Vec<ModuleInfo>),
    Usb(Vec<DriverBinding>),
    Pci(Vec<DriverBinding>),
    KernelLog(Vec<LogRecord>),
}

pub trait DriverSource: Send + std::fmt::Debug {
    fn host(&self) -> &str;
    fn collect(&self, key: SourceKey) -> Result<Collected, LabError>;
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
struct LinuxSource {
    host: String,
}

impl DriverSource for LinuxSource {
    fn host(&self) -> &str {
        &self.host
    }

    fn collect(&self, key: SourceKey) -> Result<Collected, LabError> {
        match key {
            SourceKey::Modules => Ok(Collected::Modules(parse_modules(&execute("lsmod", &[])?))),
            SourceKey::UsbDevices => {
                Ok(Collected::Usb(bindings_from_lsusb(&execute("lsusb", &[])?)))
            }
            SourceKey::PciDevices => Ok(Collected::Pci(bindings_from_lspci(&execute(
                "lspci",
                &["-Dnnk"],
            )?))),
            SourceKey::KernelLog => Ok(Collected::KernelLog(parse_dmesg(&execute(
                "dmesg",
                &["-T"],
            )?))),
        }
    }
}

#[derive(Debug)]
struct ContainerSource {
    name: String,
}

impl ContainerSource {
    fn run(&self, inner: &[&str]) -> Result<String, LabError> {
        let mut args = vec!["exec", self.name.as_str()];
        args.extend_from_slice(inner);
        execute("docker", &args)
    }
}

impl DriverSource for ContainerSource {
    fn host(&self) -> &str {
        &self.name
    }

    fn collect(&self, key: SourceKey) -> Result<Collected, LabError> {
        match key {
            SourceKey::Modules => Ok(Collected::Modules(parse_modules(
                &self.run(&["cat", "/proc/modules"])?,
            ))),
            SourceKey::UsbDevices => Ok(Collected::Usb(parse_usb_devices_proc(
                &self.run(&["cat", "/proc/bus/usb/devices"])?,
            ))),
            SourceKey::KernelLog => Ok(Collected::KernelLog(parse_dmesg(
                &self.run(&["dmesg", "-T"])?,
            ))),
            SourceKey::PciDevices => Err(LabError::Analyze(
                "pci source is not supported in containers".into(),
            )),
        }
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

    fn collect(&self, key: SourceKey) -> Result<Collected, LabError> {
        let collected = match key {
            SourceKey::Modules => Collected::Modules(parse_modules(LSMOD_MOCK)),
            SourceKey::UsbDevices => Collected::Usb(bindings_from_lsusb(LSUSB_MOCK)),
            SourceKey::PciDevices => Collected::Pci(bindings_from_lspci(LSPCI_MOCK)),
            SourceKey::KernelLog => Collected::KernelLog(parse_dmesg(DMESG_MOCK)),
        };
        Ok(collected)
    }
}

#[derive(Debug)]
struct FileSource {
    host: String,
    dir: PathBuf,
}

impl FileSource {
    fn read(&self, file: &str) -> Result<String, LabError> {
        let path = self.dir.join(file);
        fs::read_to_string(&path).map_err(|e| LabError::Analyze(format!("{}: {e}", path.display())))
    }
}

impl DriverSource for FileSource {
    fn host(&self) -> &str {
        &self.host
    }

    fn collect(&self, key: SourceKey) -> Result<Collected, LabError> {
        match key {
            SourceKey::Modules => Ok(Collected::Modules(parse_modules(
                &self.read("modules.txt")?,
            ))),
            SourceKey::UsbDevices => {
                let text = self.read("lsusb.txt")?;
                if text.lines().any(|line| line.starts_with("T:")) {
                    Ok(Collected::Usb(parse_usb_devices_proc(&text)))
                } else {
                    Ok(Collected::Usb(bindings_from_lsusb(&text)))
                }
            }
            SourceKey::PciDevices => Ok(Collected::Pci(bindings_from_lspci(
                &self.read("lspci.txt")?,
            ))),
            SourceKey::KernelLog => Ok(Collected::KernelLog(parse_dmesg(&self.read("dmesg.txt")?))),
        }
    }
}

#[derive(Debug)]
pub struct DriverAnalyzer {
    source: Box<dyn DriverSource>,
    platform: Platform,
    window: String,
    container: Option<String>,
}

const LINUX_KEYS: &[SourceKey] = &[
    SourceKey::Modules,
    SourceKey::UsbDevices,
    SourceKey::PciDevices,
    SourceKey::KernelLog,
];

const CONTAINER_KEYS: &[SourceKey] = &[
    SourceKey::Modules,
    SourceKey::UsbDevices,
    SourceKey::KernelLog,
];

fn source_keys(platform: Platform) -> &'static [SourceKey] {
    match platform {
        Platform::Linux => LINUX_KEYS,
        Platform::Container => CONTAINER_KEYS,
    }
}

impl DriverAnalyzer {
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

    /// Collect from Linux kernel interfaces through the native C collector.
    #[cfg(feature = "native")]
    pub fn linux_native(window: impl Into<String>, host: Option<String>) -> Result<Self, LabError> {
        Self::linux_native_with(window, host, None, None)
    }

    /// Native collection with optional event-dump output or replay input.
    #[cfg(feature = "native")]
    pub fn linux_native_with(
        window: impl Into<String>,
        host: Option<String>,
        replay: Option<PathBuf>,
        dump: Option<PathBuf>,
    ) -> Result<Self, LabError> {
        let window = validate_window(window.into())?;
        Ok(Self {
            source: Box::new(native::NativeLinuxSource::with_paths(
                host.unwrap_or_else(|| "localhost".to_string()),
                replay,
                dump,
            )),
            platform: Platform::Linux,
            window,
            container: None,
        })
    }

    #[cfg(not(feature = "native"))]
    pub fn linux_native(
        window: impl Into<String>,
        _host: Option<String>,
    ) -> Result<Self, LabError> {
        let _ = window;
        Err(LabError::Config(
            "built without the `native` collector feature".into(),
        ))
    }

    #[cfg(not(feature = "native"))]
    pub fn linux_native_with(
        window: impl Into<String>,
        _host: Option<String>,
        _replay: Option<PathBuf>,
        _dump: Option<PathBuf>,
    ) -> Result<Self, LabError> {
        let _ = window;
        Err(LabError::Config(
            "built without the `native` collector feature".into(),
        ))
    }

    pub fn linux_with_native(
        window: impl Into<String>,
        host: Option<String>,
        native: bool,
    ) -> Result<Self, LabError> {
        if native {
            Self::linux_native(window, host)
        } else {
            Self::linux(window, host)
        }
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
        Self::mock_platform(host, Platform::Linux)
    }

    pub fn mock_platform(host: impl Into<String>, platform: Platform) -> Self {
        Self {
            source: Box::new(MockSource { host: host.into() }),
            platform,
            window: "1h".to_string(),
            container: (platform == Platform::Container).then(|| "mock-container".to_string()),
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
            container: (platform == Platform::Container).then(|| "bundle".to_string()),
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
        source_keys(platform)
            .iter()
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
        let mut modules = Vec::new();
        let mut bindings = Vec::new();
        let mut logs = Vec::new();
        let mut sources = Vec::new();

        for &key in source_keys(self.platform) {
            let command = key.command(&self.window, self.platform, self.container.as_deref());
            match self.source.collect(key) {
                Ok(collected) => {
                    let records = match collected {
                        Collected::Modules(mut items) => {
                            let count = items.len();
                            modules.append(&mut items);
                            count
                        }
                        Collected::Usb(mut items) | Collected::Pci(mut items) => {
                            let count = items.len();
                            bindings.append(&mut items);
                            count
                        }
                        Collected::KernelLog(mut items) => {
                            let count = items.len();
                            logs.append(&mut items);
                            count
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

        let graph = build_graph(&modules, &bindings, &logs);
        let mut findings = findings_from_records(&sources, &logs, &bindings);
        findings.extend(graph_findings(&graph));

        Ok(DriverSnapshot {
            host: self.host().to_string(),
            platform: self.platform,
            collected_at: now(),
            window: self.window.clone(),
            sources,
            modules,
            bindings,
            logs,
            findings,
            graph,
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

fn findings_from_records(
    sources: &[SourceStatus],
    logs: &[LogRecord],
    bindings: &[DriverBinding],
) -> Vec<Finding> {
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
    for record in logs {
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
    for binding in bindings {
        if binding.driver == "unknown" {
            findings.push(Finding {
                severity: Severity::Warning,
                code: "driver_unbound".to_string(),
                target: binding.object.clone(),
                message: format!("no driver class reported for {}", binding.object),
            });
        }
    }
    findings
}

fn add_node(
    nodes: &mut BTreeMap<String, GraphNode>,
    id: &str,
    kind: NodeKind,
    label: &str,
    attrs: BTreeMap<String, String>,
) {
    nodes.entry(id.to_string()).or_insert_with(|| GraphNode {
        id: id.to_string(),
        kind,
        label: label.to_string(),
        attrs,
    });
}

fn push_edge(
    edges: &mut Vec<GraphEdge>,
    seen: &mut BTreeSet<(String, String, EdgeKind)>,
    from: &str,
    to: &str,
    kind: EdgeKind,
) {
    let key = (from.to_string(), to.to_string(), kind);
    if seen.insert(key) {
        edges.push(GraphEdge {
            from: from.to_string(),
            to: to.to_string(),
            kind,
        });
    }
}

fn build_graph(
    modules: &[ModuleInfo],
    bindings: &[DriverBinding],
    logs: &[LogRecord],
) -> DriverGraph {
    let mut nodes: BTreeMap<String, GraphNode> = BTreeMap::new();
    let mut edges: Vec<GraphEdge> = Vec::new();
    let mut seen: BTreeSet<(String, String, EdgeKind)> = BTreeSet::new();

    for module in modules {
        let id = format!("module:{}", module.name);
        let mut attrs = BTreeMap::new();
        attrs.insert("size".to_string(), module.size.to_string());
        attrs.insert("refs".to_string(), module.refs.to_string());
        add_node(&mut nodes, &id, NodeKind::Module, &module.name, attrs);
        for user in &module.used_by {
            let user_id = format!("module:{user}");
            add_node(
                &mut nodes,
                &user_id,
                NodeKind::Module,
                user,
                BTreeMap::new(),
            );
            // `used_by` on module M lists modules that depend on M.
            push_edge(&mut edges, &mut seen, &user_id, &id, EdgeKind::DependsOn);
        }
    }

    for binding in bindings {
        let (kind, prefix) = if binding.bus == "pci" {
            (NodeKind::PciDevice, "pci")
        } else {
            (NodeKind::UsbDevice, "usb")
        };
        let id = format!("{prefix}:{}", binding.object);
        let mut attrs = BTreeMap::new();
        attrs.insert("class".to_string(), binding.class.clone());
        if let Some(v) = &binding.vendor_id {
            attrs.insert("vendor_id".to_string(), v.clone());
        }
        if let Some(v) = &binding.product_id {
            attrs.insert("product_id".to_string(), v.clone());
        }
        if let Some(v) = &binding.product_name {
            attrs.insert("product_name".to_string(), v.clone());
        }
        add_node(&mut nodes, &id, kind, &binding.object, attrs);

        if !matches!(binding.driver.as_str(), "unknown" | "not reported" | "") {
            let driver_id = format!("driver:{}", binding.driver);
            add_node(
                &mut nodes,
                &driver_id,
                NodeKind::Driver,
                &binding.driver,
                BTreeMap::new(),
            );
            push_edge(&mut edges, &mut seen, &id, &driver_id, EdgeKind::Binds);
        }
    }

    let mut kernel_added = false;
    for record in logs.iter().filter(|r| is_error_message(&r.message)) {
        let target = if record.subsystem.is_empty() {
            record.process.clone()
        } else {
            record.subsystem.clone()
        };
        let kernel_id = "kernel";
        if !kernel_added {
            add_node(
                &mut nodes,
                kernel_id,
                NodeKind::Kernel,
                "kernel",
                BTreeMap::new(),
            );
            kernel_added = true;
        }
        let target_id = format!("subsystem:{target}");
        add_node(
            &mut nodes,
            &target_id,
            NodeKind::Subsystem,
            &target,
            BTreeMap::new(),
        );
        push_edge(
            &mut edges,
            &mut seen,
            kernel_id,
            &target_id,
            EdgeKind::Mentions,
        );
    }

    DriverGraph {
        nodes: nodes.into_values().collect(),
        edges,
    }
}

fn collect_cycles<'a>(
    node: &'a str,
    adj: &BTreeMap<&'a str, Vec<&'a str>>,
    state: &mut BTreeMap<&'a str, u8>,
    stack: &mut Vec<&'a str>,
    cycles: &mut BTreeSet<Vec<String>>,
) {
    state.insert(node, 1);
    stack.push(node);
    if let Some(nexts) = adj.get(node) {
        for &next in nexts {
            match state.get(next).copied().unwrap_or(0) {
                0 => collect_cycles(next, adj, state, stack, cycles),
                1 => {
                    if let Some(pos) = stack.iter().position(|&n| n == next) {
                        let mut cycle: Vec<String> =
                            stack[pos..].iter().map(|s| s.to_string()).collect();
                        cycle.sort();
                        cycles.insert(cycle);
                    }
                }
                _ => {}
            }
        }
    }
    stack.pop();
    state.insert(node, 2);
}

fn graph_findings(graph: &DriverGraph) -> Vec<Finding> {
    let mut adj: BTreeMap<&str, Vec<&str>> = BTreeMap::new();
    for edge in &graph.edges {
        if edge.kind == EdgeKind::DependsOn {
            adj.entry(edge.from.as_str())
                .or_default()
                .push(edge.to.as_str());
        }
    }
    let mut state: BTreeMap<&str, u8> = BTreeMap::new();
    let mut stack: Vec<&str> = Vec::new();
    let mut cycles: BTreeSet<Vec<String>> = BTreeSet::new();
    for &start in adj.keys() {
        if state.get(start).copied().unwrap_or(0) == 0 {
            collect_cycles(start, &adj, &mut state, &mut stack, &mut cycles);
        }
    }
    let labels: BTreeMap<&str, &str> = graph
        .nodes
        .iter()
        .map(|node| (node.id.as_str(), node.label.as_str()))
        .collect();
    cycles
        .into_iter()
        .map(|cycle| {
            let mut names: Vec<&str> = cycle
                .iter()
                .map(|id| labels.get(id.as_str()).copied().unwrap_or(id.as_str()))
                .collect();
            names.sort_unstable();
            let target = names.join(",");
            Finding {
                severity: Severity::Error,
                code: "module_cycle".to_string(),
                target,
                message: format!("kernel module dependency cycle: {}", names.join(" -> ")),
            }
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
                bus: "usb".to_string(),
                class: "usb".to_string(),
                driver: "not reported".to_string(),
                vendor_id: Some(vendor_id.to_string()),
                product_id: Some(product_id.to_string()),
                product_name: product_name.map(|name| name.trim().to_string()),
            })
        })
        .collect()
}

fn parse_usb_devices_proc(text: &str) -> Vec<DriverBinding> {
    fn kv<'a>(line: &'a str, key: &str) -> Option<&'a str> {
        let idx = line.find(key)?;
        let rest = line[idx + key.len()..].trim_start();
        let end = rest.find(|c: char| c.is_whitespace()).unwrap_or(rest.len());
        let value = rest[..end].trim();
        (!value.is_empty()).then_some(value)
    }

    let mut out = Vec::new();
    let mut current: Option<DriverBinding> = None;
    for line in text.lines() {
        if line.starts_with("T:") {
            if let Some(previous) = current.take() {
                out.push(previous);
            }
            let bus = kv(line, "Bus=").unwrap_or("?");
            let dev = kv(line, "Dev#=").unwrap_or("?");
            current = Some(DriverBinding {
                object: format!("Bus {bus} Device {dev}"),
                bus: "usb".to_string(),
                class: "usb".to_string(),
                driver: "not reported".to_string(),
                vendor_id: None,
                product_id: None,
                product_name: None,
            });
        } else if let Some(binding) = current.as_mut() {
            if line.starts_with("P:") {
                if let Some(v) = kv(line, "Vendor=") {
                    binding.vendor_id = Some(v.to_string());
                }
                if let Some(v) = kv(line, "ProdID=") {
                    binding.product_id = Some(v.to_string());
                }
            } else if line.starts_with("S:") {
                if let Some(name) = line
                    .trim()
                    .strip_prefix("S:")
                    .map(str::trim)
                    .and_then(|rest| rest.strip_prefix("Product="))
                {
                    binding.product_name = Some(name.trim().to_string());
                }
            }
        }
    }
    if let Some(last) = current {
        out.push(last);
    }
    out
}

fn parse_lspci_ids(text: &str) -> (Option<String>, Option<String>) {
    let mut result = (None, None);
    let mut rest = text;
    while let Some(start) = rest.find('[') {
        let after = &rest[start + 1..];
        let Some(end) = after.find(']') else {
            break;
        };
        let inside = &after[..end];
        if let Some((vendor, product)) = inside.split_once(':') {
            let vendor = vendor.trim();
            let product = product.trim();
            if !vendor.is_empty()
                && !product.is_empty()
                && vendor.chars().all(|c| c.is_ascii_hexdigit())
                && product.chars().all(|c| c.is_ascii_hexdigit())
            {
                result = (Some(vendor.to_string()), Some(product.to_string()));
            }
        }
        rest = &after[end + 1..];
    }
    result
}

fn bindings_from_lspci(text: &str) -> Vec<DriverBinding> {
    let mut out = Vec::new();
    let mut current: Option<DriverBinding> = None;
    for line in text.lines() {
        let indented = line.chars().next().is_some_and(|c| c.is_whitespace());
        if indented {
            if let Some(binding) = current.as_mut() {
                if let Some(driver) = line.trim().strip_prefix("Kernel driver in use:") {
                    let driver = driver.trim();
                    if !driver.is_empty() {
                        binding.driver = driver.to_string();
                    }
                }
            }
            continue;
        }
        if let Some(previous) = current.take() {
            out.push(previous);
        }
        let Some((bdf, rest)) = line.split_once(' ') else {
            continue;
        };
        let class = rest
            .split(" [")
            .next()
            .unwrap_or(rest)
            .split(':')
            .next()
            .unwrap_or(rest)
            .trim()
            .to_string();
        let description = rest
            .split_once("]: ")
            .map(|(_, tail)| tail.trim())
            .unwrap_or(rest.trim());
        let description = description
            .rfind(" [")
            .map(|idx| description[..idx].trim())
            .unwrap_or(description);
        let (vendor_id, product_id) = parse_lspci_ids(rest);
        current = Some(DriverBinding {
            object: bdf.to_string(),
            bus: "pci".to_string(),
            class,
            driver: "unknown".to_string(),
            vendor_id,
            product_id,
            product_name: (!description.is_empty()).then(|| description.to_string()),
        });
    }
    if let Some(last) = current {
        out.push(last);
    }
    out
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
    fn parses_mock_linux_module_and_usb_inventory() {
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
        assert_eq!(bindings[1].bus, "usb");
    }

    #[test]
    fn parses_proc_usb_devices_for_containers() {
        let bindings = parse_usb_devices_proc(USB_DEVICES_PROC_MOCK);
        assert_eq!(bindings.len(), 1);
        assert_eq!(bindings[0].object, "Bus 01 Device 3");
        assert_eq!(bindings[0].vendor_id.as_deref(), Some("1234"));
        assert_eq!(bindings[0].product_id.as_deref(), Some("5678"));
        assert_eq!(
            bindings[0].product_name.as_deref(),
            Some("ScopeBridge Lab Interface")
        );
    }

    #[test]
    fn parses_lspci_and_flags_unbound_devices() {
        let bindings = bindings_from_lspci(LSPCI_MOCK);
        assert_eq!(bindings.len(), 3);
        assert_eq!(bindings[0].object, "0000:00:14.0");
        assert_eq!(bindings[0].class, "USB controller");
        assert_eq!(bindings[0].driver, "xhci_hcd");
        assert_eq!(bindings[0].vendor_id.as_deref(), Some("8086"));
        assert_eq!(bindings[0].product_id.as_deref(), Some("9ded"));
        assert_eq!(bindings[1].driver, "e1000e");
        assert_eq!(bindings[2].driver, "unknown");
        assert_eq!(bindings[2].vendor_id.as_deref(), Some("10de"));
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
    fn mock_snapshot_collects_all_sources_and_builds_graph() {
        let snapshot = DriverAnalyzer::mock("lab-host").snapshot().unwrap();
        assert_eq!(snapshot.host, "lab-host");
        assert_eq!(snapshot.platform, Platform::Linux);
        assert_eq!(snapshot.sources.len(), 4);
        assert!(snapshot.sources.iter().all(|s| s.ok));
        assert_eq!(snapshot.modules.len(), 3);
        assert_eq!(snapshot.bindings.len(), 5); // 2 usb + 3 pci
        assert_eq!(snapshot.logs.len(), 2);
        assert!(snapshot
            .findings
            .iter()
            .any(|f| f.code == "driver_log_error"));
        assert!(snapshot
            .findings
            .iter()
            .any(|f| f.code == "driver_unbound" && f.target == "0000:01:00.0"));

        // Graph: bound devices point at driver nodes.
        assert!(snapshot
            .graph
            .edges
            .iter()
            .any(|e| e.kind == EdgeKind::Binds && e.to == "driver:xhci_hcd"));
        assert!(snapshot.graph.nodes.iter().any(|n| n.id == "kernel"));
        assert!(snapshot
            .graph
            .edges
            .iter()
            .any(|e| e.kind == EdgeKind::Mentions));
    }

    #[test]
    fn mock_container_snapshot_uses_container_sources() {
        let analyzer = DriverAnalyzer::mock_platform("lab-container", Platform::Container);
        let snapshot = analyzer.snapshot().unwrap();
        assert_eq!(snapshot.platform, Platform::Container);
        assert_eq!(snapshot.sources.len(), 3);
        assert_eq!(snapshot.modules.len(), 3);
        assert_eq!(snapshot.bindings.len(), 2);
        assert_eq!(snapshot.logs.len(), 2);
    }

    #[test]
    fn detects_module_dependency_cycles() {
        let modules = vec![
            ModuleInfo {
                name: "alpha".into(),
                size: 1,
                refs: 0,
                used_by: vec!["beta".into()],
            },
            ModuleInfo {
                name: "beta".into(),
                size: 1,
                refs: 0,
                used_by: vec!["alpha".into()],
            },
        ];
        let graph = build_graph(&modules, &[], &[]);
        let findings = graph_findings(&graph);
        assert_eq!(findings.len(), 1);
        assert_eq!(findings[0].code, "module_cycle");
        assert_eq!(findings[0].target, "alpha,beta");
    }

    #[test]
    fn container_commands_use_docker_exec() {
        let command = SourceKey::Modules.command("1h", Platform::Container, Some("lab-runner"));
        assert_eq!(command, "docker exec lab-runner cat /proc/modules");
        let pci = SourceKey::PciDevices.command("1h", Platform::Linux, None);
        assert_eq!(pci, "lspci -Dnnk");
    }

    #[test]
    fn reads_evidence_bundle() {
        let dir = std::env::temp_dir().join("driveranalyzer-evidence-test-v2");
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("modules.txt"), LSMOD_MOCK).unwrap();
        fs::write(dir.join("lsusb.txt"), LSUSB_MOCK).unwrap();
        fs::write(dir.join("lspci.txt"), LSPCI_MOCK).unwrap();
        fs::write(dir.join("dmesg.txt"), DMESG_MOCK).unwrap();

        let linux = DriverAnalyzer::files(&dir, "bundle", Platform::Linux)
            .snapshot()
            .unwrap();
        assert_eq!(linux.modules.len(), 3);
        assert_eq!(linux.bindings.len(), 5);
        assert_eq!(linux.logs.len(), 2);

        // A proc-style USB dump replays through the container parser.
        fs::write(dir.join("lsusb.txt"), USB_DEVICES_PROC_MOCK).unwrap();
        let container = DriverAnalyzer::files(&dir, "bundle", Platform::Container)
            .snapshot()
            .unwrap();
        assert_eq!(container.bindings.len(), 1);
        assert_eq!(container.bindings[0].object, "Bus 01 Device 3");

        fs::remove_dir_all(&dir).ok();
    }

    #[test]
    fn rejects_invalid_window() {
        assert!(DriverAnalyzer::linux("1h", None).is_ok());
        assert!(DriverAnalyzer::linux("24h", None).is_ok());
        assert!(DriverAnalyzer::linux("--last;rm", None).is_err());
        assert!(DriverAnalyzer::linux("abc", None).is_err());
        assert!(DriverAnalyzer::container("", "1h").is_err());
    }

    #[test]
    fn native_backend_is_feature_gated() {
        let result = DriverAnalyzer::linux_native("1h", None);
        if cfg!(feature = "native") {
            assert!(result.is_ok());
        } else {
            assert!(result.is_err());
        }
    }
}
