use std::collections::HashMap;
use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::engine::config::{InstrumentConfig, LabConfig};
use crate::engine::debug::{DebugClient, DebugHandle, LogEvent, MockDebugTarget};
use crate::engine::error::LabError;
use crate::engine::oscilloscope::Oscilloscope;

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
    ScopeQuery {
        instrument: String,
        command: String,
    },
    ScopeCapture {
        instrument: String,
        channels: Vec<u8>,
    },
    DebugStatus {
        instrument: String,
    },
    DebugRead32 {
        instrument: String,
        addr: u64,
    },
    DebugWrite32 {
        instrument: String,
        addr: u64,
        value: u32,
    },
    DebugStep {
        instrument: String,
        #[serde(default = "one")]
        count: u64,
    },
    DebugHalt {
        instrument: String,
    },
    DebugResume {
        instrument: String,
    },
}

fn one() -> u64 {
    1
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
    mocks: HashMap<String, MockDebugTarget>,
}

impl LabRunner {
    pub fn new(config: LabConfig) -> Self {
        Self {
            config,
            mocks: HashMap::new(),
        }
    }

    fn scope_settings(&self, name: &str) -> Result<(String, u16, Vec<u8>, u64), LabError> {
        match self.config.instruments.get(name) {
            Some(InstrumentConfig::Scope {
                addr,
                port,
                channels,
                timeout_ms,
                ..
            }) => {
                let channels = if channels.is_empty() {
                    vec![1]
                } else {
                    channels.clone()
                };
                Ok((addr.clone(), *port, channels, *timeout_ms))
            }
            Some(_) => Err(LabError::Config(format!(
                "instrument '{name}' is not a scope"
            ))),
            None => Err(LabError::Config(format!("unknown instrument '{name}'"))),
        }
    }

    async fn debug_handle(&mut self, name: &str) -> Result<DebugHandle, LabError> {
        match self.config.instruments.get(name) {
            Some(InstrumentConfig::MockDebug { target }) => {
                let target = target.clone().unwrap_or_else(|| name.to_string());
                let mock = self
                    .mocks
                    .remove(name)
                    .unwrap_or_else(|| MockDebugTarget::new(target));
                Ok(DebugHandle::Mock(mock))
            }
            Some(InstrumentConfig::Debug {
                addr,
                port,
                timeout_ms,
            }) => {
                let handle = DebugClient::connect(addr, *port, *timeout_ms).await?;
                Ok(DebugHandle::Tcp(handle))
            }
            Some(_) => Err(LabError::Config(format!(
                "instrument '{name}' is not a debug target"
            ))),
            None => Err(LabError::Config(format!("unknown instrument '{name}'"))),
        }
    }

    fn restore_debug(&mut self, name: &str, handle: DebugHandle) {
        if let DebugHandle::Mock(m) = handle {
            self.mocks.insert(name.to_string(), m);
        }
    }

    pub async fn run(&mut self, scenario: &Scenario) -> Result<ScenarioResult, LabError> {
        let mut steps = Vec::new();
        let mut logs = Vec::new();
        for (index, step) in scenario.steps.iter().enumerate() {
            let kind = step_kind(step).to_string();
            match self.execute(step).await {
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

    async fn execute(&mut self, step: &Step) -> Result<(Value, Vec<LogEvent>), LabError> {
        match step {
            Step::ScopeQuery {
                instrument,
                command,
            } => {
                let (addr, port, _, timeout_ms) = self.scope_settings(instrument)?;
                let mut scope = Oscilloscope::new().with_timeout(timeout_ms);
                scope.connect(&addr, Some(port)).await?;
                let reply = scope.query(command).await;
                scope.disconnect().await;
                let reply = reply?;
                let logs = vec![LogEvent::new(
                    "info",
                    instrument,
                    "scope_query",
                    format!("{command} -> {reply}"),
                )];
                Ok((json!({ "reply": reply }), logs))
            }
            Step::ScopeCapture {
                instrument,
                channels,
            } => {
                let (addr, port, default_channels, timeout_ms) = self.scope_settings(instrument)?;
                let channels = if channels.is_empty() {
                    default_channels
                } else {
                    channels.clone()
                };
                let mut scope = Oscilloscope::new().with_timeout(timeout_ms);
                scope.connect(&addr, Some(port)).await?;
                let wf = scope.get_all_waveforms(&channels).await;
                scope.disconnect().await;
                let wf = wf?;
                let logs = vec![LogEvent::new(
                    "info",
                    instrument,
                    "scope_capture",
                    format!(
                        "{} channel(s), {} samples/channel",
                        wf.data_matrix.len(),
                        wf.time_axis.len()
                    ),
                )];
                Ok((
                    json!({
                        "time_axis": wf.time_axis,
                        "data_matrix": wf.data_matrix,
                        "channels": wf.channels,
                        "failed": wf.failed,
                        "sample_rate": wf.sample_rate,
                    }),
                    logs,
                ))
            }
            Step::DebugStatus { instrument } => {
                let mut h = self.debug_handle(instrument).await?;
                let status = h.status().await;
                let logs = h.logs();
                self.restore_debug(instrument, h);
                let status = status?;
                Ok((serde_json::to_value(status).map_err(LabError::Json)?, logs))
            }
            Step::DebugRead32 { instrument, addr } => {
                let mut h = self.debug_handle(instrument).await?;
                let value = h.read32(*addr).await;
                let logs = h.logs();
                self.restore_debug(instrument, h);
                let value = value?;
                Ok((json!({ "addr": addr, "value": value }), logs))
            }
            Step::DebugWrite32 {
                instrument,
                addr,
                value,
            } => {
                let mut h = self.debug_handle(instrument).await?;
                let result = h.write32(*addr, *value).await;
                let logs = h.logs();
                self.restore_debug(instrument, h);
                result?;
                Ok((json!({ "addr": addr, "value": value }), logs))
            }
            Step::DebugStep { instrument, count } => {
                let mut h = self.debug_handle(instrument).await?;
                let cycles = h.step(*count).await;
                let logs = h.logs();
                self.restore_debug(instrument, h);
                let cycles = cycles?;
                Ok((json!({ "count": count, "cycles": cycles }), logs))
            }
            Step::DebugHalt { instrument } => {
                let mut h = self.debug_handle(instrument).await?;
                let result = h.halt().await;
                let logs = h.logs();
                self.restore_debug(instrument, h);
                result?;
                Ok((json!({ "halted": true }), logs))
            }
            Step::DebugResume { instrument } => {
                let mut h = self.debug_handle(instrument).await?;
                let result = h.resume().await;
                let logs = h.logs();
                self.restore_debug(instrument, h);
                result?;
                Ok((json!({ "halted": false }), logs))
            }
        }
    }
}

fn step_kind(step: &Step) -> &'static str {
    match step {
        Step::ScopeQuery { .. } => "scope_query",
        Step::ScopeCapture { .. } => "scope_capture",
        Step::DebugStatus { .. } => "debug_status",
        Step::DebugRead32 { .. } => "debug_read32",
        Step::DebugWrite32 { .. } => "debug_write32",
        Step::DebugStep { .. } => "debug_step",
        Step::DebugHalt { .. } => "debug_halt",
        Step::DebugResume { .. } => "debug_resume",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_scenario() {
        let yaml = r#"
name: bringup
steps:
  - kind: debug_status
    instrument: mockdebug
  - kind: debug_read32
    instrument: mockdebug
    addr: 2147483648
"#;
        let s = Scenario::from_yaml(yaml).unwrap();
        assert_eq!(s.steps.len(), 2);
    }

    #[tokio::test]
    async fn runs_mock_steps() {
        let cfg = LabConfig::default_config().unwrap();
        let scenario = Scenario::from_yaml(
            r#"
name: mock
steps:
  - kind: debug_status
    instrument: mockdebug
  - kind: debug_read32
    instrument: mockdebug
    addr: 2147483648
  - kind: debug_step
    instrument: mockdebug
    count: 2
"#,
        )
        .unwrap();
        let mut runner = LabRunner::new(cfg);
        let result = runner.run(&scenario).await.unwrap();
        assert!(result.steps.iter().all(|s| s.ok));
        assert!(!result.logs.is_empty());
    }
}
