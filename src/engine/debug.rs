use std::collections::BTreeMap;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use serde_json::Value;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio::time::timeout;

use crate::engine::error::LabError;

fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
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

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct DebugStatus {
    pub target: String,
    pub halted: bool,
    pub pc: u64,
    pub cycles: u64,
}

#[derive(Debug, Serialize)]
struct Request {
    op: String,
    addr: Option<u64>,
    value: Option<u32>,
    count: Option<u64>,
}

impl Request {
    fn new(op: &str) -> Self {
        Self {
            op: op.to_string(),
            addr: None,
            value: None,
            count: None,
        }
    }
    fn addr(mut self, a: u64) -> Self {
        self.addr = Some(a);
        self
    }
    fn value(mut self, v: u32) -> Self {
        self.value = Some(v);
        self
    }
    fn count(mut self, c: u64) -> Self {
        self.count = Some(c);
        self
    }
}

#[derive(Debug, Deserialize)]
struct Response {
    ok: bool,
    #[serde(default)]
    data: Option<Value>,
    #[serde(default)]
    error: Option<String>,
}

#[derive(Debug, Clone)]
pub struct MockDebugTarget {
    target: String,
    regs: BTreeMap<u64, u32>,
    mem: Vec<u8>,
    halted: bool,
    pc: u64,
    cycles: u64,
    logs: Vec<LogEvent>,
}

impl Default for MockDebugTarget {
    fn default() -> Self {
        Self::new("neorv-mock")
    }
}

impl MockDebugTarget {
    pub fn new(target: impl Into<String>) -> Self {
        let target = target.into();
        let mut regs = BTreeMap::new();
        regs.insert(0x8000_0000, 0xDEAD_BEEF);
        regs.insert(0x8000_0004, 0x0000_1234);
        Self {
            target,
            regs,
            mem: vec![0u8; 256],
            halted: false,
            pc: 0x8000_0000,
            cycles: 0,
            logs: Vec::new(),
        }
    }

    fn log(&mut self, op: &str, message: impl Into<String>) {
        self.logs
            .push(LogEvent::new("info", &self.target, op, message));
    }

    pub fn status(&mut self) -> Result<DebugStatus, LabError> {
        self.log("status", "mock status");
        Ok(DebugStatus {
            target: self.target.clone(),
            halted: self.halted,
            pc: self.pc,
            cycles: self.cycles,
        })
    }

    pub fn read32(&mut self, addr: u64) -> Result<u32, LabError> {
        let value = if let Some(v) = self.regs.get(&addr) {
            *v
        } else if addr < self.mem.len() as u64 {
            let i = addr as usize;
            u32::from_le_bytes([
                self.mem[i],
                self.mem[i + 1],
                self.mem[i + 2],
                self.mem[i + 3],
            ])
        } else {
            return Err(LabError::Debug(format!(
                "read32 out of range: 0x{addr:08x}"
            )));
        };
        self.log("read32", format!("0x{addr:08x} -> 0x{value:08x}"));
        Ok(value)
    }

    pub fn write32(&mut self, addr: u64, value: u32) -> Result<(), LabError> {
        self.regs.insert(addr, value);
        if addr < self.mem.len() as u64 {
            let i = addr as usize;
            self.mem[i..i + 4].copy_from_slice(&value.to_le_bytes());
        }
        self.log("write32", format!("0x{addr:08x} <- 0x{value:08x}"));
        Ok(())
    }

    pub fn step(&mut self, count: u64) -> Result<u64, LabError> {
        self.pc = self.pc.wrapping_add(4u64.wrapping_mul(count));
        self.cycles = self.cycles.wrapping_add(count);
        self.log("step", format!("{count} step(s), pc=0x{:08x}", self.pc));
        Ok(self.cycles)
    }

    pub fn halt(&mut self) -> Result<(), LabError> {
        self.halted = true;
        self.log("halt", "target halted");
        Ok(())
    }

    pub fn resume(&mut self) -> Result<(), LabError> {
        self.halted = false;
        self.log("resume", "target running");
        Ok(())
    }

    pub fn drain_logs(&mut self) -> Vec<LogEvent> {
        self.logs.drain(..).collect()
    }
}

#[derive(Debug)]
pub struct DebugClient {
    stream: TcpStream,
    timeout: Duration,
    target: String,
    logs: Vec<LogEvent>,
}

impl DebugClient {
    pub async fn connect(addr: &str, port: u16, timeout_ms: u64) -> Result<Self, LabError> {
        let endpoint = format!("{addr}:{port}");
        let dur = Duration::from_millis(timeout_ms);
        let stream = timeout(dur, TcpStream::connect(&endpoint))
            .await
            .map_err(|_| LabError::Debug(format!("timeout connecting to {endpoint}")))?
            .map_err(|e| LabError::Debug(format!("connect {endpoint}: {e}")))?;
        stream.set_nodelay(true).ok();
        Ok(Self {
            stream,
            timeout: dur,
            target: endpoint,
            logs: Vec::new(),
        })
    }

    fn log(&mut self, op: &str, message: impl Into<String>) {
        self.logs
            .push(LogEvent::new("info", &self.target, op, message));
    }

    async fn call(&mut self, req: Request) -> Result<Value, LabError> {
        let mut line = serde_json::to_string(&req)?;
        line.push('\n');
        timeout(self.timeout, self.stream.write_all(line.as_bytes()))
            .await
            .map_err(|_| LabError::Debug("write timeout".into()))?
            .map_err(|e| LabError::Debug(format!("write: {e}")))?;
        let mut buf = Vec::new();
        let mut byte = [0u8; 1];
        loop {
            let n = timeout(self.timeout, self.stream.read(&mut byte))
                .await
                .map_err(|_| LabError::Debug("read timeout".into()))?
                .map_err(|e| LabError::Debug(format!("read: {e}")))?;
            if n == 0 {
                return Err(LabError::Debug("probe closed connection".into()));
            }
            buf.push(byte[0]);
            if byte[0] == b'\n' {
                break;
            }
        }
        let resp: Response = serde_json::from_slice(&buf)?;
        if resp.ok {
            self.log(&req.op, "ok");
            Ok(resp.data.unwrap_or(Value::Null))
        } else {
            let msg = resp.error.unwrap_or_else(|| "probe error".into());
            self.log(&req.op, &msg);
            Err(LabError::Debug(msg))
        }
    }

    pub async fn status(&mut self) -> Result<DebugStatus, LabError> {
        let v = self.call(Request::new("status")).await?;
        serde_json::from_value(v).map_err(LabError::Json)
    }

    pub async fn read32(&mut self, addr: u64) -> Result<u32, LabError> {
        let v = self.call(Request::new("read32").addr(addr)).await?;
        v.as_u64()
            .map(|x| x as u32)
            .ok_or_else(|| LabError::Debug("read32 did not return an integer".into()))
    }

    pub async fn write32(&mut self, addr: u64, value: u32) -> Result<(), LabError> {
        let _ = self
            .call(Request::new("write32").addr(addr).value(value))
            .await?;
        Ok(())
    }

    pub async fn step(&mut self, count: u64) -> Result<u64, LabError> {
        let v = self.call(Request::new("step").count(count)).await?;
        v.as_u64()
            .ok_or_else(|| LabError::Debug("step did not return a count".into()))
    }

    pub async fn halt(&mut self) -> Result<(), LabError> {
        let _ = self.call(Request::new("halt")).await?;
        Ok(())
    }

    pub async fn resume(&mut self) -> Result<(), LabError> {
        let _ = self.call(Request::new("resume")).await?;
        Ok(())
    }

    pub fn drain_logs(&mut self) -> Vec<LogEvent> {
        self.logs.drain(..).collect()
    }
}

#[derive(Debug)]
pub enum DebugHandle {
    Mock(MockDebugTarget),
    Tcp(DebugClient),
}

impl DebugHandle {
    pub fn target(&self) -> String {
        match self {
            Self::Mock(m) => m.target.clone(),
            Self::Tcp(c) => c.target.clone(),
        }
    }
    pub async fn status(&mut self) -> Result<DebugStatus, LabError> {
        match self {
            Self::Mock(m) => m.status(),
            Self::Tcp(c) => c.status().await,
        }
    }
    pub async fn read32(&mut self, addr: u64) -> Result<u32, LabError> {
        match self {
            Self::Mock(m) => m.read32(addr),
            Self::Tcp(c) => c.read32(addr).await,
        }
    }
    pub async fn write32(&mut self, addr: u64, value: u32) -> Result<(), LabError> {
        match self {
            Self::Mock(m) => m.write32(addr, value),
            Self::Tcp(c) => c.write32(addr, value).await,
        }
    }
    pub async fn step(&mut self, count: u64) -> Result<u64, LabError> {
        match self {
            Self::Mock(m) => m.step(count),
            Self::Tcp(c) => c.step(count).await,
        }
    }
    pub async fn halt(&mut self) -> Result<(), LabError> {
        match self {
            Self::Mock(m) => m.halt(),
            Self::Tcp(c) => c.halt().await,
        }
    }
    pub async fn resume(&mut self) -> Result<(), LabError> {
        match self {
            Self::Mock(m) => m.resume(),
            Self::Tcp(c) => c.resume().await,
        }
    }
    pub fn logs(&mut self) -> Vec<LogEvent> {
        match self {
            Self::Mock(m) => m.drain_logs(),
            Self::Tcp(c) => c.drain_logs(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mock_read_write() {
        let mut m = MockDebugTarget::default();
        assert_eq!(m.read32(0x8000_0000).unwrap(), 0xDEAD_BEEF);
        m.write32(0x8000_0100, 0xCAFE_BABE).unwrap();
        assert_eq!(m.read32(0x8000_0100).unwrap(), 0xCAFE_BABE);
    }

    #[test]
    fn mock_step() {
        let mut m = MockDebugTarget::default();
        m.halt().unwrap();
        assert!(m.status().unwrap().halted);
        m.step(2).unwrap();
        let s = m.status().unwrap();
        assert_eq!(s.pc, 0x8000_0008);
        assert_eq!(s.cycles, 2);
        assert!(!m.drain_logs().is_empty());
    }
}
