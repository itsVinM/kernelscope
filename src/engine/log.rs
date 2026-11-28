use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};

fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LogEvent {
    pub ts: u64,
    pub level: String,
    pub target: String,
    pub op: String,
    pub message: String,
}

impl LogEvent {
    pub fn new(level: &str, target: &str, op: &str, message: impl Into<String>) -> Self {
        Self {
            ts: now(),
            level: level.to_string(),
            target: target.to_string(),
            op: op.to_string(),
            message: message.into(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn log_event_carries_op_and_level() {
        let e = LogEvent::new("warn", "macbook", "analyze", "unbound driver");
        assert_eq!(e.level, "warn");
        assert_eq!(e.target, "macbook");
        assert_eq!(e.op, "analyze");
        assert!(e.ts > 0);
    }
}
