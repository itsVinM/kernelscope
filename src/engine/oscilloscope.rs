use std::collections::HashMap;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio::time::timeout;

#[derive(Debug, thiserror::Error)]
pub enum ScopeError {
    #[error("connection: {0}")]
    Connection(String),
    #[error("acquisition: {0}")]
    Acquisition(String),
    #[error("config: {0}")]
    Config(String),
    #[error("io: {0}")]
    Io(String),
}

// ── YAML driver table ─────────────────────────────────────────────

#[derive(Debug, Clone, Deserialize)]
struct ScopeLibrary {
    ip_config: Option<IpConfig>,
    #[serde(rename = "OSCILLOSCOPES")]
    scopes: HashMap<String, ScopeSpec>,
}

#[derive(Debug, Clone, Deserialize)]
struct IpConfig {
    port: u16,
}

#[derive(Debug, Clone, Deserialize)]
struct ScopeSpec {
    #[allow(dead_code)]
    description: String,
    #[allow(dead_code)]
    default_ip: String,
    idn_pattern: String,
    endian: String,
    quirks: String,
    cmds: HashMap<String, String>,
}

// ── Setting/getting command dispatch ───────────────────────────────

const SETTINGS: &[(&str, &str, &[&str])] = &[
    ("channel_on", "set_ch_on", &["ch"]),
    ("channel_off", "set_ch_off", &["ch"]),
    ("vertical_scale", "set_v_scale", &["ch", "val"]),
    ("vertical_offset", "set_v_offset", &["ch", "val"]),
    ("coupling", "set_coupling", &["ch", "val"]),
    ("timebase", "set_h_scale", &["val"]),
    ("time_position", "set_h_pos", &["val"]),
    ("trigger_source", "set_trig_source", &["ch"]),
    ("trigger_level", "set_trig_level", &["ch", "val"]),
    ("trigger_slope", "set_trig_slope", &["ch", "val"]),
];

const GETTINGS: &[(&str, &str, &[&str])] = &[
    ("channel_check", "check_ch", &["ch"]),
    ("vertical_scale", "get_v_scale", &["ch"]),
    ("vertical_offset", "get_v_offset", &["ch"]),
    ("coupling", "get_coupling", &["ch"]),
    ("timebase", "get_h_scale", &[]),
    ("time_position", "get_h_pos", &[]),
    ("trigger_source", "get_trig_source", &["ch"]),
    ("trigger_level", "get_trig_level", &["ch"]),
    ("trigger_slope", "get_trig_slope", &["ch"]),
];

fn find_in<'a>(table: &'a [(&str, &str, &[&str])], name: &str) -> Option<(&'a str, &'a [&'a str])> {
    table
        .iter()
        .find(|(n, _, _)| *n == name)
        .map(|(_, c, p)| (*c, *p))
}

// ── I/O helpers ─────────────────────────────────────────────────────

/// Read one `\n`-terminated line from the stream.
async fn read_line(stream: &mut TcpStream, dur: Duration) -> Result<String, ScopeError> {
    let mut buf = Vec::new();
    let mut byte = [0u8; 1];
    loop {
        let n = timeout(dur, stream.read(&mut byte))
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

/// Parse an SCPI binary block: `#<digit-count><length><data>`.
async fn read_binary_block(stream: &mut TcpStream) -> Result<Vec<u8>, ScopeError> {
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
            return Err(ScopeError::Acquisition(
                "connection closed during binary read".into(),
            ));
        }
        off += n;
    }
    let _ = stream.read(&mut byte).await;
    Ok(data)
}

// ── Oscilloscope ────────────────────────────────────────────────────

/// A single entry of the multi-brand driver table: who it matches, how to
/// talk to it, and its full SCPI command set.
#[derive(Debug, Clone, Serialize)]
pub struct BrandInfo {
    pub brand: String,
    pub description: String,
    pub default_ip: String,
    pub idn_pattern: String,
    pub endian: String,
    pub quirks: String,
    /// `(command name, SCPI template)` pairs, sorted by name.
    pub commands: Vec<(String, String)>,
}

pub struct Oscilloscope {
    brand: String,
    spec: ScopeSpec,
    stream: Option<TcpStream>,
    timeout_ms: u64,
    default_port: u16,
    active: Vec<u8>,
    instrument_id: String,
}

impl Oscilloscope {
    fn load_library() -> Result<ScopeLibrary, String> {
        let yaml = include_str!("oscilloscope.yaml");
        serde_yaml::from_str(yaml).map_err(|e| format!("YAML parse: {e}"))
    }

    /// List supported brands.
    pub fn brands() -> Result<Vec<String>, ScopeError> {
        let mut b: Vec<_> = Self::load_library()
            .map_err(ScopeError::Config)?
            .scopes
            .into_keys()
            .collect();
        b.sort();
        Ok(b)
    }

    /// Public, serializable view of one brand's driver entry.
    pub fn brand_info(brand: &str) -> Result<BrandInfo, ScopeError> {
        Self::brand_table()?
            .into_iter()
            .find(|b| b.brand == brand)
            .ok_or_else(|| {
                ScopeError::Config(format!(
                    "unknown brand '{brand}', available: {}",
                    Self::brands().unwrap_or_default().join(", ")
                ))
            })
    }

    /// Full multi-brand driver table: every supported brand and its SCPI
    /// command set, ready to serialize (CLI, `/brands` API, docs).
    pub fn brand_table() -> Result<Vec<BrandInfo>, ScopeError> {
        let lib = Self::load_library().map_err(ScopeError::Config)?;
        let mut out: Vec<BrandInfo> = lib
            .scopes
            .into_iter()
            .map(|(brand, spec)| BrandInfo {
                brand,
                description: spec.description,
                default_ip: spec.default_ip,
                idn_pattern: spec.idn_pattern,
                endian: spec.endian,
                quirks: spec.quirks,
                commands: {
                    let mut c: Vec<(String, String)> = spec.cmds.into_iter().collect();
                    c.sort_by(|a, b| a.0.cmp(&b.0));
                    c
                },
            })
            .collect();
        out.sort_by(|a, b| a.brand.cmp(&b.brand));
        Ok(out)
    }

    /// Probe an endpoint with `*IDN?` and match the reply against the driver table.
    pub async fn detect_brand(
        addr: &str,
        port: u16,
        timeout_ms: u64,
    ) -> Result<String, ScopeError> {
        let ep = format!("{addr}:{port}");
        let dur = Duration::from_millis(timeout_ms);
        let mut stream = timeout(dur, TcpStream::connect(&ep))
            .await
            .map_err(|_| ScopeError::Connection(format!("timeout to {ep}")))?
            .map_err(|e| ScopeError::Connection(format!("{ep}: {e}")))?;

        let _ = timeout(dur, stream.write_all(b"*IDN?\n")).await;
        let idn = read_line(&mut stream, dur).await.unwrap_or_default();
        let _ = stream.shutdown().await;
        let idn_upper = idn.to_uppercase();

        let lib = Self::load_library().map_err(ScopeError::Config)?;
        lib.scopes
            .iter()
            .find(|(_, spec)| idn_upper.contains(&spec.idn_pattern.to_uppercase()))
            .map(|(brand, _)| brand.clone())
            .ok_or_else(|| {
                ScopeError::Config(format!("no brand matches *IDN? response: {idn_upper}"))
            })
    }

    /// Detect the brand, then open a connection to the default port.
    pub async fn from_ip(
        addr: &str,
        port: Option<u16>,
        timeout_ms: u64,
    ) -> Result<Self, ScopeError> {
        let probe = port.unwrap_or(5025);
        let brand = Self::detect_brand(addr, probe, timeout_ms).await?;
        let mut scope = Self::new(&brand, timeout_ms)?;
        scope
            .connect(addr, port.unwrap_or(scope.default_port))
            .await?;
        Ok(scope)
    }

    pub fn new(brand: &str, timeout_ms: u64) -> Result<Self, ScopeError> {
        let lib = Self::load_library().map_err(ScopeError::Config)?;
        let spec = lib.scopes.get(brand).cloned().ok_or_else(|| {
            let mut avail: Vec<_> = lib.scopes.keys().cloned().collect();
            avail.sort();
            ScopeError::Config(format!(
                "unknown brand '{brand}', available: {}",
                avail.join(", ")
            ))
        })?;
        let default_port = lib.ip_config.as_ref().map(|c| c.port).unwrap_or(5025);
        Ok(Self {
            brand: brand.to_string(),
            spec,
            stream: None,
            timeout_ms,
            default_port,
            active: Vec::new(),
            instrument_id: "OFFLINE".into(),
        })
    }

    pub fn brand(&self) -> &str {
        &self.brand
    }
    pub fn default_port(&self) -> u16 {
        self.default_port
    }
    pub fn is_connected(&self) -> bool {
        self.stream.is_some()
    }
    pub fn active_channels(&self) -> Vec<u8> {
        self.active.clone()
    }
    pub fn instrument_id(&self) -> &str {
        &self.instrument_id
    }

    // ── Connection ─────────────────────────────────────────────

    pub async fn connect(&mut self, addr: &str, port: u16) -> Result<(), ScopeError> {
        let ep = format!("{addr}:{port}");
        let dur = Duration::from_millis(self.timeout_ms);
        self.stream = Some(
            timeout(dur, TcpStream::connect(&ep))
                .await
                .map_err(|_| ScopeError::Connection(format!("timeout to {ep}")))?
                .map_err(|e| ScopeError::Connection(format!("{ep}: {e}")))?,
        );

        if !self.spec.quirks.is_empty() {
            self.write_cmd(&self.spec.quirks.clone()).await?;
        }

        self.instrument_id = self
            .query("*IDN?")
            .await
            .unwrap_or_else(|_| "UNKNOWN".into());

        self.active.clear();
        for ch in 1..=4 {
            if let Ok(cmd) = self.cmd("check_ch", &[("ch", &ch.to_string())]) {
                if let Ok(resp) = self.query(&cmd).await {
                    let t = resp.trim();
                    if t == "1" || t.eq_ignore_ascii_case("ON") {
                        self.active.push(ch);
                    }
                }
            }
        }
        Ok(())
    }

    pub async fn close(&mut self) {
        if let Some(mut s) = self.stream.take() {
            let _ = s.shutdown().await;
        }
        self.active.clear();
    }

    // ── Low-level I/O ──────────────────────────────────────────

    async fn write_cmd(&mut self, cmd: &str) -> Result<(), ScopeError> {
        let s = self
            .stream
            .as_mut()
            .ok_or_else(|| ScopeError::Connection("not connected".into()))?;
        timeout(Duration::from_millis(self.timeout_ms), async {
            s.write_all(cmd.as_bytes()).await?;
            s.write_all(b"\n").await
        })
        .await
        .map_err(|_| ScopeError::Io("write timeout".into()))?
        .map_err(|e| ScopeError::Io(format!("write: {e}")))
    }

    /// Send a command without reading a reply.
    pub async fn write(&mut self, cmd: &str) -> Result<(), ScopeError> {
        self.write_cmd(cmd).await
    }

    /// Send a command and read one reply line.
    pub async fn query(&mut self, cmd: &str) -> Result<String, ScopeError> {
        self.write_cmd(cmd).await?;
        let s = self
            .stream
            .as_mut()
            .ok_or_else(|| ScopeError::Connection("not connected".into()))?;
        read_line(s, Duration::from_millis(self.timeout_ms)).await
    }

    /// Send a command and decode an SCPI binary block as `f32` samples.
    pub async fn query_binary(&mut self, cmd: &str) -> Result<Vec<f64>, ScopeError> {
        self.write_cmd(cmd).await?;
        let s = self
            .stream
            .as_mut()
            .ok_or_else(|| ScopeError::Connection("not connected".into()))?;
        let raw = timeout(Duration::from_millis(self.timeout_ms), read_binary_block(s))
            .await
            .map_err(|_| ScopeError::Io("binary read timeout".into()))??;

        let big = self.spec.endian.eq_ignore_ascii_case("big");
        Ok(raw
            .chunks_exact(4)
            .map(|b| {
                let v = if big {
                    f32::from_be_bytes([b[0], b[1], b[2], b[3]])
                } else {
                    f32::from_le_bytes([b[0], b[1], b[2], b[3]])
                };
                v as f64
            })
            .collect())
    }

    // ── Command dispatch ───────────────────────────────────────

    /// Substitute `{name}` placeholders in a per-brand command template.
    pub fn cmd(&self, name: &str, subs: &[(&str, &str)]) -> Result<String, ScopeError> {
        let tpl = self.spec.cmds.get(name).ok_or_else(|| {
            ScopeError::Config(format!("command '{name}' not found for '{}'", self.brand))
        })?;
        if subs.is_empty() {
            return Ok(tpl.clone());
        }
        let mut s = tpl.clone();
        for (k, v) in subs {
            let pat = format!("{{{k}}}");
            if let Some(start) = s.find(&pat) {
                s.replace_range(start..start + pat.len(), v);
            }
        }
        Ok(s)
    }

    pub fn commands(&self) -> Vec<String> {
        let mut k: Vec<_> = self.spec.cmds.keys().cloned().collect();
        k.sort();
        k
    }

    pub async fn setting(&mut self, name: &str, kwargs: &[(&str, &str)]) -> Result<(), ScopeError> {
        let (ck, _) = find_in(SETTINGS, name)
            .ok_or_else(|| ScopeError::Config(format!("unknown setting '{name}'")))?;
        let cmd = self.cmd(ck, kwargs)?;
        self.write_cmd(&cmd).await?;
        // Channel on/off side-effect: keep the active list in sync.
        if let Some((_, v)) = kwargs.iter().find(|(k, _)| *k == "ch") {
            if let Ok(ch) = v.parse::<u8>() {
                match name {
                    "channel_on" if !self.active.contains(&ch) => self.active.push(ch),
                    "channel_off" => self.active.retain(|&c| c != ch),
                    _ => {}
                }
            }
        }
        Ok(())
    }

    pub async fn getting(
        &mut self,
        name: &str,
        kwargs: &[(&str, &str)],
    ) -> Result<String, ScopeError> {
        let (ck, _) = find_in(GETTINGS, name)
            .ok_or_else(|| ScopeError::Config(format!("unknown getting '{name}'")))?;
        let cmd = self.cmd(ck, kwargs)?;
        let resp = self.query(&cmd).await?;
        match name {
            "channel_check" => {
                let t = resp.trim();
                Ok(if t == "1" || t.eq_ignore_ascii_case("ON") {
                    "1".into()
                } else {
                    "0".into()
                })
            }
            _ => Ok(resp),
        }
    }

    pub fn available_settings() -> Vec<&'static str> {
        SETTINGS.iter().map(|(n, _, _)| *n).collect()
    }
    pub fn available_gettings() -> Vec<&'static str> {
        GETTINGS.iter().map(|(n, _, _)| *n).collect()
    }

    // ── Instrument actions ─────────────────────────────────────

    pub async fn reset(&mut self) -> Result<(), ScopeError> {
        self.write_cmd(&self.cmd("reset", &[])?).await
    }
    pub async fn autoset(&mut self) -> Result<(), ScopeError> {
        self.write_cmd(&self.cmd("autoset", &[])?).await
    }
    pub async fn run(&mut self) -> Result<(), ScopeError> {
        self.write_cmd(&self.cmd("run", &[])?).await
    }
    pub async fn stop(&mut self) -> Result<(), ScopeError> {
        self.write_cmd(&self.cmd("stop", &[])?).await
    }
    pub async fn single(&mut self) -> Result<(), ScopeError> {
        self.write_cmd(&self.cmd("single", &[])?).await
    }

    // ── Waveform acquisition ───────────────────────────────────

    pub async fn get_waveform(&mut self, channel: &str) -> Result<Vec<f64>, ScopeError> {
        if self.spec.cmds.contains_key("set_source") {
            let cmd = self.cmd("set_source", &[("ch", channel)])?;
            let _ = self.write_cmd(&cmd).await;
        }
        let _ = self.write_cmd(":WAVeform:FORMat ASCII").await;
        let raw_cmd = self.cmd("get_raw", &[("ch", channel)])?;
        let raw = self.query(&raw_cmd).await?;
        parse_waveform_csv(&raw)
    }

    pub async fn get_all_waveforms(&mut self) -> Result<WaveformResult, ScopeError> {
        if self.active.is_empty() {
            return Err(ScopeError::Acquisition("no active channels".into()));
        }

        let sr = self.query(":ACQuire:SRATe?").await?;
        let sample_rate: f64 = sr
            .trim()
            .parse()
            .map_err(|e| ScopeError::Acquisition(format!("parse sample rate '{sr}': {e}")))?;

        let mut data_matrix = Vec::new();
        let mut failed = Vec::new();

        let channels: Vec<u8> = self.active.clone();
        for ch in &channels {
            let ch_str = ch.to_string();
            if self.spec.cmds.contains_key("set_source") {
                if let Ok(cmd) = self.cmd("set_source", &[("ch", &ch_str)]) {
                    let _ = self.write_cmd(&cmd).await;
                }
            }
            match self.cmd("get_raw", &[("ch", &ch_str)]) {
                Ok(cmd) => match self.query_binary(&cmd).await {
                    Ok(d) if !d.is_empty() => data_matrix.push(d),
                    _ => failed.push(*ch),
                },
                Err(_) => failed.push(*ch),
            }
        }

        if data_matrix.is_empty() {
            return Err(ScopeError::Acquisition(format!(
                "all channels failed: {failed:?}"
            )));
        }

        let min_len = data_matrix.iter().map(|d| d.len()).min().unwrap_or(0);
        let data_matrix: Vec<Vec<f64>> = data_matrix
            .into_iter()
            .map(|d| d[..min_len].to_vec())
            .collect();
        let time_axis: Vec<f64> = (0..min_len).map(|i| i as f64 / sample_rate).collect();
        let ts = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_secs();

        let channels = self
            .active
            .iter()
            .map(|c| c.to_string())
            .collect::<Vec<_>>()
            .join(",");
        let failed_str = failed
            .iter()
            .map(|c| c.to_string())
            .collect::<Vec<_>>()
            .join(",");

        let mut meta = HashMap::new();
        meta.insert("sample_rate".into(), format!("{sample_rate:.0}"));
        meta.insert("channels".into(), channels);
        meta.insert("failed_channels".into(), failed_str);
        meta.insert("num_samples".into(), min_len.to_string());
        meta.insert("timestamp".into(), ts.to_string());
        meta.insert("instrument".into(), self.instrument_id.clone());

        Ok(WaveformResult {
            time_axis,
            data_matrix,
            metadata: meta,
        })
    }
}

pub struct WaveformResult {
    pub time_axis: Vec<f64>,
    pub data_matrix: Vec<Vec<f64>>,
    pub metadata: HashMap<String, String>,
}

// ── Helpers ─────────────────────────────────────────────────────────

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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn brands_load() {
        let b = Oscilloscope::brands().unwrap();
        assert!(b.len() > 0);
        assert!(b.windows(2).all(|w| w[0] <= w[1]));
    }

    #[test]
    fn unknown_brand_error() {
        assert!(Oscilloscope::new("FAKE_BRAND", 5000).is_err());
    }

    #[test]
    fn parse_waveform_csv_ok() {
        assert_eq!(
            parse_waveform_csv("1.0,2.0,3.0").unwrap(),
            vec![1.0, 2.0, 3.0]
        );
    }

    #[test]
    fn parse_waveform_csv_empty() {
        assert!(parse_waveform_csv("").unwrap().is_empty());
    }

    #[test]
    fn cmd_format() {
        let scope = Oscilloscope::new("RS", 5000).unwrap();
        assert_eq!(
            scope
                .cmd("set_v_scale", &[("ch", "1"), ("val", "0.5")])
                .unwrap(),
            "CHANnel1:SCALe 0.5"
        );
    }

    #[test]
    fn cmd_simple() {
        let scope = Oscilloscope::new("RS", 5000).unwrap();
        assert_eq!(scope.cmd("reset", &[]).unwrap(), "*RST");
    }

    #[test]
    fn cmd_missing() {
        assert!(Oscilloscope::new("RS", 5000)
            .unwrap()
            .cmd("nonexistent", &[])
            .is_err());
    }

    #[test]
    fn available_settings_not_empty() {
        assert!(!Oscilloscope::available_settings().is_empty());
        assert!(!Oscilloscope::available_gettings().is_empty());
    }

    #[test]
    fn tcp_instrument_initial_state() {
        let instr = Oscilloscope::new("RS", 5000).unwrap();
        assert_eq!(instr.brand(), "RS");
        assert!(!instr.is_connected());
        assert!(instr.active_channels().is_empty());
    }
}
