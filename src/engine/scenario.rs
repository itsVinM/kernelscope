use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::engine::analyze::{DriverAnalyzer, Finding, Platform, Severity};
use crate::engine::config::{InstrumentConfig, LabConfig};
use crate::engine::error::LabError;
use crate::engine::log::LogEvent;

#[derive(Debug, Clone, Deserialize)]
pub struct Scenario {
    pub name: String,
    #[serde(default)]
    pub steps: Vec<Step>,
}

impl Scenario {
    pub fn from_yaml(text: &str) -> Result<Self, LabError> {
        serde_yaml::from_str(text).map_err(|e| LabError::Yaml(e.to_string()))
    }
    pub fn from_file(path: &Path) -> Result<Self, LabError> {
        let text = fs::read_to_string(path).map_err(|e| LabError::Io(e.to_string()))?;
        Self::from_yaml(&text)
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum Step {
    AnalyzeSummary { instrument: String },
    AnalyzeModules { instrument: String },
    AnalyzePci { instrument: String },
    AnalyzeBindings { instrument: String },
    AnalyzeLogs { instrument: String },
}

#[derive(Debug, Clone, Serialize)]
pub struct StepResult {
    pub index: usize,
    pub kind: String,
    pub ok: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub data: Option<Value>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
}

#[derive(Debug, Serialize)]
pub struct ScenarioResult {
    pub name: String,
    pub steps: Vec<StepResult>,
    pub logs: Vec<LogEvent>,
}

#[derive(Debug)]
pub struct LabRunner {
    config: LabConfig,
}

impl LabRunner {
    pub fn new(config: LabConfig) -> Self {
        Self { config }
    }

    fn analyzer(&self, name: &str) -> Result<DriverAnalyzer, LabError> {
        match self.config.instruments.get(name) {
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

    pub fn run(&self, scenario: &Scenario) -> Result<ScenarioResult, LabError> {
        let mut steps = Vec::new();
        let mut logs = Vec::new();
        for (index, step) in scenario.steps.iter().enumerate() {
            let kind = step_kind(step).to_string();
            match self.execute(step) {
                Ok((data, step_logs)) => {
                    logs.extend(step_logs);
                    steps.push(StepResult {
                        index,
                        kind,
                        ok: true,
                        data: Some(data),
                        error: None,
                    });
                }
                Err(e) => {
                    logs.push(LogEvent::new("error", "runner", &kind, e.to_string()));
                    steps.push(StepResult {
                        index,
                        kind,
                        ok: false,
                        data: None,
                        error: Some(e.to_string()),
                    });
                }
            }
        }
        Ok(ScenarioResult {
            name: scenario.name.clone(),
            steps,
            logs,
        })
    }

    fn execute(&self, step: &Step) -> Result<(Value, Vec<LogEvent>), LabError> {
        let instrument = match step {
            Step::AnalyzeSummary { instrument }
            | Step::AnalyzeModules { instrument }
            | Step::AnalyzePci { instrument }
            | Step::AnalyzeBindings { instrument }
            | Step::AnalyzeLogs { instrument } => instrument,
        };
        let snapshot = self.analyzer(instrument)?.snapshot()?;
        let op = step_kind(step);
        let logs = finding_logs(instrument, op, &snapshot.findings);
        let data = match step {
            Step::AnalyzeSummary { .. } => {
                serde_json::to_value(snapshot).map_err(LabError::Json)?
            }
            Step::AnalyzeModules { .. } => json!({
                "host": snapshot.host,
                "count": snapshot.modules.len(),
                "modules": snapshot.modules,
            }),
            Step::AnalyzePci { .. } => {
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
            Step::AnalyzeBindings { .. } => json!({
                "host": snapshot.host,
                "count": snapshot.bindings.len(),
                "bindings": snapshot.bindings,
            }),
            Step::AnalyzeLogs { .. } => json!({
                "host": snapshot.host,
                "count": snapshot.logs.len(),
                "logs": snapshot.logs,
                "findings": snapshot.findings,
            }),
        };
        Ok((data, logs))
    }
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

fn step_kind(step: &Step) -> &'static str {
    match step {
        Step::AnalyzeSummary { .. } => "analyze_summary",
        Step::AnalyzeModules { .. } => "analyze_modules",
        Step::AnalyzePci { .. } => "analyze_pci",
        Step::AnalyzeBindings { .. } => "analyze_bindings",
        Step::AnalyzeLogs { .. } => "analyze_logs",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_scenario() {
        let yaml = r#"
name: driver-check
steps:
  - kind: analyze_summary
    instrument: mockanalyze
  - kind: analyze_logs
    instrument: mockanalyze
"#;
        let scenario = Scenario::from_yaml(yaml).unwrap();
        assert_eq!(scenario.steps.len(), 2);
    }

    #[test]
    fn runs_mock_steps() {
        let cfg = LabConfig::default_config().unwrap();
        let scenario = Scenario::from_yaml(
            r#"
name: mock
steps:
  - kind: analyze_summary
    instrument: mockanalyze
  - kind: analyze_modules
    instrument: mockanalyze
  - kind: analyze_pci
    instrument: mockanalyze
  - kind: analyze_logs
    instrument: mockanalyze
"#,
        )
        .unwrap();
        let runner = LabRunner::new(cfg);
        let result = runner.run(&scenario).unwrap();
        assert!(result.steps.iter().all(|s| s.ok));
        assert!(!result.logs.is_empty());
        let pci = result.steps[2].data.as_ref().unwrap();
        assert_eq!(pci["count"], 3);
    }
}
