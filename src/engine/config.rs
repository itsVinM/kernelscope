use std::collections::HashMap;
use std::fs;
use std::path::Path;

use serde::Deserialize;

use crate::engine::analyze::Platform;
use crate::engine::error::LabError;

fn default_schema() -> u32 {
    2
}
fn default_window() -> String {
    "1h".to_string()
}
fn default_platform() -> Platform {
    Platform::Linux
}

pub const DEFAULT_CONFIG: &str = r#"
schema_version: 2
instruments:
  analyze:
    kind: analyze
    platform: linux
    window: 1h
    host: localhost
    native: true
  linux:
    kind: analyze
    platform: linux
    window: 1h
    host: lab-host
  linux_native:
    kind: analyze
    platform: linux
    window: 1h
    host: lab-host
    native: true
  container:
    kind: analyze
    platform: container
    container: lab-runner
    window: 1h
  bundle:
    kind: analyze_files
    dir: ./bundle
    platform: linux
    host: lab-host
  mockanalyze:
    kind: mock_analyze
    host: mock-host
"#;

#[derive(Debug, Clone, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum InstrumentConfig {
    Analyze {
        #[serde(default = "default_platform")]
        platform: Platform,
        #[serde(default = "default_window")]
        window: String,
        #[serde(default)]
        host: Option<String>,
        #[serde(default)]
        container: Option<String>,
        /// Use the native C collector instead of shelling out.
        #[serde(default)]
        native: bool,
    },
    MockAnalyze {
        #[serde(default)]
        host: Option<String>,
    },
    AnalyzeFiles {
        dir: String,
        #[serde(default = "default_platform")]
        platform: Platform,
        #[serde(default)]
        host: Option<String>,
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
        assert_eq!(cfg.schema_version, 2);
        assert!(cfg.instruments.contains_key("analyze"));
        assert!(cfg.instruments.contains_key("linux"));
        assert!(cfg.instruments.contains_key("linux_native"));
        assert!(cfg.instruments.contains_key("container"));
        assert!(cfg.instruments.contains_key("bundle"));
        assert!(cfg.instruments.contains_key("mockanalyze"));
    }

    #[test]
    fn native_flag_defaults_to_false() {
        let cfg = LabConfig::from_yaml(
            r#"
instruments:
  linux:
    kind: analyze
    platform: linux
"#,
        )
        .unwrap();
        match cfg.instruments.get("linux") {
            Some(InstrumentConfig::Analyze { native, .. }) => assert!(!native),
            other => panic!("unexpected instrument: {other:?}"),
        }
    }
}
