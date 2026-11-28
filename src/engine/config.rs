use std::collections::HashMap;
use std::fs;
use std::path::Path;

use serde::Deserialize;

use crate::engine::error::LabError;

fn default_timeout() -> u64 {
    5000
}
fn default_port() -> u16 {
    5025
}
fn default_channels() -> Vec<u8> {
    vec![1]
}
fn default_schema() -> u32 {
    1
}

pub const DEFAULT_CONFIG: &str = r#"
schema_version: 1
instruments:
  scope:
    kind: scope
    addr: 127.0.0.1
    port: 5025
    brand: RIGOL
    channels: [1]
    timeout_ms: 5000
  debug:
    kind: debug
    addr: 127.0.0.1
    port: 4001
    timeout_ms: 2000
  mockdebug:
    kind: mock_debug
    target: neorv-mock
"#;

#[derive(Debug, Clone, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum InstrumentConfig {
    Scope {
        addr: String,
        #[serde(default = "default_port")]
        port: u16,
        #[serde(default)]
        brand: Option<String>,
        #[serde(default = "default_channels")]
        channels: Vec<u8>,
        #[serde(default = "default_timeout")]
        timeout_ms: u64,
    },
    Debug {
        addr: String,
        #[serde(default = "default_port")]
        port: u16,
        #[serde(default = "default_timeout")]
        timeout_ms: u64,
    },
    MockDebug {
        #[serde(default)]
        target: Option<String>,
    },
}

#[derive(Debug, Clone, Deserialize)]
pub struct LabConfig {
    #[serde(default = "default_schema")]
    pub schema_version: u32,
    pub instruments: HashMap<String, InstrumentConfig>,
}

impl LabConfig {
    pub fn from_yaml(text: &str) -> Result<Self, LabError> {
        serde_yaml::from_str(text).map_err(|e| LabError::Yaml(e.to_string()))
    }
    pub fn from_file(path: &Path) -> Result<Self, LabError> {
        let text = fs::read_to_string(path).map_err(|e| LabError::Io(e.to_string()))?;
        Self::from_yaml(&text)
    }
    pub fn default_config() -> Result<Self, LabError> {
        Self::from_yaml(DEFAULT_CONFIG)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_default_config() {
        let cfg = LabConfig::default_config().unwrap();
        assert_eq!(cfg.schema_version, 1);
        assert!(cfg.instruments.contains_key("scope"));
        assert!(cfg.instruments.contains_key("debug"));
        assert!(cfg.instruments.contains_key("mockdebug"));
    }
}
