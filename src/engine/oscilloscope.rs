use std::time::Duration;
use thiserror::Error;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio::time::timeout;

#[derive(Debug, Error)]
pub enum ScopeError {
    #[error("connection: {0}")]
    Connection(String),
    #[error("acquisition: {0}")]
    Acquisition(String),
    #[error("io: {0}")]
    Io(String),
}

const DEFAULT_TIMEOUT_MS: u64 = 5000;
const DEFAULT_PORT: u16 = 5025;

pub struct Oscilloscope {
    stream: Option<TcpStream>,
    timeout: Duration,
    connected: bool,
}

impl Oscilloscope {
    pub fn new() -> Self {
        Self {
            stream: None,
            timeout: Duration::from_millis(DEFAULT_TIMEOUT_MS),
            connected: false,
        }
    }

    pub fn with_timeout(mut self, ms: u64) -> Self {
        self.timeout = Duration::from_millis(ms);
        self
    }

    pub async fn connect(&mut self, addr: &str, port: Option<u16>) -> Result<(), ScopeError> {
        let port = port.unwrap_or(DEFAULT_PORT);
        let ep = format!("{addr}:{port}");
        let stream = timeout(self.timeout, TcpStream::connect(&ep))
            .await
            .map_err(|_| ScopeError::Connection(format!("timeout to {ep}")))?
            .map_err(|e| ScopeError::Connection(format!("{ep}: {e}")))?;

        stream.set_nodelay(true).ok();
        self.stream = Some(stream);
        self.connected = true;
        Ok(())
    }

    pub async fn disconnect(&mut self) {
        if let Some(mut s) = self.stream.take() {
            let _ = s.shutdown().await;
        }
        self.connected = false;
    }

    pub fn is_connected(&self) -> bool {
        self.connected
    }

    /// Send a raw SCPI command (no reply expected)
    pub async fn write(&mut self, cmd: &str) -> Result<(), ScopeError> {
        self.write_raw(cmd).await
    }

    /// Send a command and read one line response
    pub async fn query(&mut self, cmd: &str) -> Result<String, ScopeError> {
        self.write_raw(cmd).await?;
        self.read_line().await
    }

    /// Send a command and read binary block data (SCPI # format)
    pub async fn query_binary(&mut self, cmd: &str) -> Result<Vec<u8>, ScopeError> {
        self.write_raw(cmd).await?;
        self.read_binary_block().await
    }

    /// Get waveform as f64 samples from ASCII data
    pub async fn get_waveform_ascii(&mut self, channel: u8) -> Result<Vec<f64>, ScopeError> {
        let cmd = format!(
            ":WAVeform:SOURce CHANnel{};:WAVeform:FORMat ASCII;:WAVeform:DATA?",
            channel
        );
        let resp = self.query(&cmd).await?;
        parse_waveform_csv(&resp)
    }

    /// Get waveform as f64 samples from binary data (faster)
    pub async fn get_waveform_binary(&mut self, channel: u8) -> Result<Vec<f64>, ScopeError> {
        let cmd = format!(
            ":WAVeform:SOURce CHANnel{};:WAVeform:FORMat REAL;:WAVeform:DATA?",
            channel
        );
        let raw = self.query_binary(&cmd).await?;
        parse_binary_f32(&raw)
    }

    /// Get all active channel waveforms in parallel
    pub async fn get_all_waveforms(
        &mut self,
        channels: &[u8],
    ) -> Result<WaveformResult, ScopeError> {
        let sample_rate: f64 = self
            .query(":ACQuire:SRATe?")
            .await?
            .trim()
            .parse()
            .map_err(|e| ScopeError::Acquisition(format!("parse sample rate: {e}")))?;

        let mut data_matrix = Vec::new();
        let mut failed = Vec::new();

        for &ch in channels {
            match self.get_waveform_binary(ch).await {
                Ok(d) if !d.is_empty() => data_matrix.push(d),
                _ => failed.push(ch),
            }
        }

        if data_matrix.is_empty() {
            return Err(ScopeError::Acquisition("all channels failed".into()));
        }

        let min_len = data_matrix.iter().map(|d| d.len()).min().unwrap_or(0);
        let data_matrix: Vec<Vec<f64>> = data_matrix
            .into_iter()
            .map(|d| d[..min_len].to_vec())
            .collect();
        let time_axis: Vec<f64> = (0..min_len).map(|i| i as f64 / sample_rate).collect();

        Ok(WaveformResult {
            time_axis,
            data_matrix,
            channels: channels.to_vec(),
            failed: failed.clone(),
            sample_rate,
        })
    }

    // ── Low-level I/O ─────────────────────────────────────────────────

    async fn write_raw(&mut self, cmd: &str) -> Result<(), ScopeError> {
        let stream = self
            .stream
            .as_mut()
            .ok_or_else(|| ScopeError::Connection("not connected".into()))?;

        timeout(self.timeout, async {
            stream.write_all(cmd.as_bytes()).await?;
            stream.write_all(b"\n").await
        })
        .await
        .map_err(|_| ScopeError::Io("write timeout".into()))?
        .map_err(|e| ScopeError::Io(format!("write: {e}")))
    }

    async fn read_line(&mut self) -> Result<String, ScopeError> {
        let stream = self
            .stream
            .as_mut()
            .ok_or_else(|| ScopeError::Connection("not connected".into()))?;

        let mut buf = Vec::new();
        let mut byte = [0u8; 1];
        loop {
            let n = timeout(self.timeout, stream.read(&mut byte))
                .await
                .map_err(|_| ScopeError::Io("read timeout".into()))?
                .map_err(|e| ScopeError::Io(format!("read: {e}")))?;
            if n == 0 {
                return Err(ScopeError::Io("connection closed".into()));
            }
            if byte[0] == b'\n' {
                break;
            }
            buf.push(byte[0]);
        }
        Ok(String::from_utf8_lossy(&buf).trim().to_string())
    }

    async fn read_binary_block(&mut self) -> Result<Vec<u8>, ScopeError> {
        let stream = self
            .stream
            .as_mut()
            .ok_or_else(|| ScopeError::Connection("not connected".into()))?;

        let mut byte = [0u8; 1];
        loop {
            stream
                .read_exact(&mut byte)
                .await
                .map_err(|e| ScopeError::Acquisition(format!("read header: {e}")))?;
            if byte[0] == b'#' {
                break;
            }
        }

        stream
            .read_exact(&mut byte)
            .await
            .map_err(|e| ScopeError::Acquisition(format!("read digit count: {e}")))?;
        let dc = (byte[0] - b'0') as usize;
        if dc == 0 || dc > 12 {
            return Err(ScopeError::Acquisition(format!(
                "invalid digit count: {dc}"
            )));
        }

        let mut len_buf = [0u8; 12];
        stream
            .read_exact(&mut len_buf[..dc])
            .await
            .map_err(|e| ScopeError::Acquisition(format!("read length: {e}")))?;
        let data_len: usize = core::str::from_utf8(&len_buf[..dc])
            .map_err(|e| ScopeError::Acquisition(format!("parse length: {e}")))?
            .parse()
            .map_err(|e| ScopeError::Acquisition(format!("parse length: {e}")))?;

        let mut data = vec![0u8; data_len];
        let mut off = 0;
        while off < data_len {
            let n = stream
                .read(&mut data[off..])
                .await
                .map_err(|e| ScopeError::Acquisition(format!("read data: {e}")))?;
            if n == 0 {
                return Err(ScopeError::Acquisition("connection closed".into()));
            }
            off += n;
        }
        let _ = stream.read(&mut byte).await; // trailing newline
        Ok(data)
    }
}

pub struct WaveformResult {
    pub time_axis: Vec<f64>,
    pub data_matrix: Vec<Vec<f64>>,
    pub channels: Vec<u8>,
    pub failed: Vec<u8>,
    pub sample_rate: f64,
}

fn parse_waveform_csv(raw: &str) -> Result<Vec<f64>, ScopeError> {
    let body = raw.trim();
    let start = body
        .find(|c: char| c.is_ascii_digit() || c == '.' || c == '-' || c == '+')
        .unwrap_or(body.len());
    let data = &body[start..];
    if data.is_empty() {
        return Ok(Vec::new());
    }
    data.split(',')
        .map(|s| {
            s.trim()
                .parse::<f64>()
                .map_err(|e| ScopeError::Acquisition(format!("parse '{s}': {e}")))
        })
        .collect()
}

fn parse_binary_f32(raw: &[u8]) -> Result<Vec<f64>, ScopeError> {
    if !raw.len().is_multiple_of(4) {
        return Err(ScopeError::Acquisition(
            "binary data length not multiple of 4".into(),
        ));
    }
    Ok(raw
        .chunks_exact(4)
        .map(|b| f32::from_le_bytes([b[0], b[1], b[2], b[3]]) as f64)
        .collect())
}

impl Default for Oscilloscope {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_csv() {
        assert_eq!(
            parse_waveform_csv("1.0,2.0,3.0").unwrap(),
            vec![1.0, 2.0, 3.0]
        );
        assert!(parse_waveform_csv("").unwrap().is_empty());
    }

    #[test]
    fn parse_binary() {
        let data = vec![0x00, 0x00, 0x80, 0x3f]; // 1.0f32 LE
        assert_eq!(parse_binary_f32(&data).unwrap(), vec![1.0]);
    }
}
