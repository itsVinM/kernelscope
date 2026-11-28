use thiserror::Error;

use crate::engine::oscilloscope::ScopeError;

#[derive(Debug, Error)]
pub enum LabError {
    #[error("config: {0}")]
    Config(String),
    #[error("scope: {0}")]
    Scope(#[from] ScopeError),
    #[error("debug: {0}")]
    Debug(String),
    #[error("json: {0}")]
    Json(#[from] serde_json::Error),
    #[error("yaml: {0}")]
    Yaml(String),
    #[error("io: {0}")]
    Io(String),
    #[error("report: {0}")]
    Report(String),
}
