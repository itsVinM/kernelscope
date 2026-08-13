use std::f64::consts::PI;
use std::sync::Arc;

use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::{TcpListener, TcpStream};
use tokio::task::JoinHandle;

/// A fake SCPI oscilloscope that speaks just enough RIGOL-flavoured SCPI for
/// the driver to exercise its real wire path (`detect_brand`, `connect`,
/// ASCII + binary waveform acquisition) — no hardware required.
///
/// ```no_run
/// # async fn demo() {
/// let mock = scopedriver::MockScope::start().await;
/// let mut scope = scopedriver::Oscilloscope::from_ip(
///     mock.addr(),
///     Some(mock.port()),
///     5000,
/// ).await.unwrap();
/// let wf = scope.get_all_waveforms().await.unwrap();
/// # }
/// ```
pub struct MockScope {
    addr: String,
    port: u16,
    handle: JoinHandle<()>,
}

#[derive(Clone)]
struct MockConfig {
    sample_rate: f64,
    n_samples: usize,
    base_freq: f64,
    active: [bool; 4],
    idn: String,
}

#[derive(Default)]
pub struct MockScopeBuilder {
    sample_rate: Option<f64>,
    n_samples: Option<usize>,
    base_freq: Option<f64>,
    active: Option<Vec<u8>>,
    idn: Option<String>,
}

impl MockScopeBuilder {
    pub fn sample_rate(mut self, sr: f64) -> Self {
        self.sample_rate = Some(sr);
        self
    }
    pub fn n_samples(mut self, n: usize) -> Self {
        self.n_samples = Some(n);
        self
    }
    pub fn base_freq(mut self, f: f64) -> Self {
        self.base_freq = Some(f);
        self
    }
    pub fn active_channels(mut self, channels: &[u8]) -> Self {
        self.active = Some(channels.to_vec());
        self
    }
    pub fn idn(mut self, idn: &str) -> Self {
        self.idn = Some(idn.to_string());
        self
    }

    pub async fn build(self) -> MockScope {
        let mut active = [false; 4];
        for &ch in self.active.as_deref().unwrap_or(&[1]) {
            if (1..=4).contains(&ch) {
                active[(ch - 1) as usize] = true;
            }
        }
        let sample_rate = self.sample_rate.unwrap_or(250_000.0);
        let n_samples = self.n_samples.unwrap_or(1024);
        // Default to 5 full cycles per buffer so the demo shows a clean
        // sine (and a clean FFT peak) instead of a partial-cycle blob.
        let base_freq = self
            .base_freq
            .unwrap_or(5.0 * sample_rate / n_samples as f64);
        let config = Arc::new(MockConfig {
            sample_rate,
            n_samples,
            base_freq,
            active,
            idn: self.idn.unwrap_or_else(|| "RIGOL TECHNOLOGIES,DS1102E,CN1234,00.01.00".into()),
        });

        let listener = TcpListener::bind("127.0.0.1:0")
            .await
            .expect("bind mock scope");
        let addr = listener
            .local_addr()
            .expect("mock scope local addr")
            .ip()
            .to_string();
        let port = listener.local_addr().expect("mock scope port").port();

        let cfg = config.clone();
        let handle = tokio::spawn(async move {
            loop {
                match listener.accept().await {
                    Ok((sock, _)) => {
                        let cfg = cfg.clone();
                        tokio::spawn(async move {
                            let _ = handle_conn(sock, cfg).await;
                        });
                    }
                    Err(_) => break,
                }
            }
        });

        MockScope { addr, port, handle }
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Mode {
    Ascii,
    Binary,
}

async fn handle_conn(mut sock: TcpStream, cfg: Arc<MockConfig>) -> std::io::Result<()> {
    let (reader, mut writer) = sock.split();
    let mut lines = BufReader::new(reader).lines();
    let mut mode = Mode::Binary;

    while let Some(line) = lines.next_line().await? {
        let l = line.trim().to_lowercase();
        let reply: Option<Vec<u8>> = if l == "*idn?" {
            Some(cfg.idn.clone().into_bytes())
        } else if let Some(rest) = l.strip_prefix(":waveform:format") {
            if rest.contains("ascii") {
                mode = Mode::Ascii;
            } else {
                mode = Mode::Binary;
            }
            None
        } else if l.starts_with(":system:language") {
            None
        } else if l.ends_with(":srate?") {
            Some(format!("{:.0}", cfg.sample_rate).into_bytes())
        } else if let Some(ch) = parse_channel(&l, ":disp?") {
            let on = cfg.active[(ch - 1) as usize];
            Some(if on { "1".into() } else { "0".into() })
        } else if l.contains(":waveform:data?") {
            let ch = parse_channel(&l, ":waveform:data?").unwrap_or(1);
            let samples = waveform(&cfg, ch);
            Some(match mode {
                Mode::Ascii => samples
                    .iter()
                    .map(|v| format!("{v:.6}"))
                    .collect::<Vec<_>>()
                    .join(",")
                    .into_bytes(),
                Mode::Binary => {
                    // Raw SCPI binary block: `#<digits><length><data>`.
                    let mut out = Vec::new();
                    let bytes: Vec<u8> = samples
                        .iter()
                        .flat_map(|v| (*v as f32).to_le_bytes())
                        .collect();
                    let len = bytes.len().to_string();
                    out.extend_from_slice(format!("#{}", len.len()).as_bytes());
                    out.extend_from_slice(len.as_bytes());
                    out.extend_from_slice(&bytes);
                    out
                }
            })
        } else {
            Some("0".into())
        };

        if let Some(r) = reply {
            writer.write_all(&r).await?;
            writer.write_all(b"\n").await?;
        }
    }
    Ok(())
}

/// Parse `:CHANnel{ch}:...` or `:WAVeform:DATA? {ch}` style requests.
fn parse_channel(line: &str, marker: &str) -> Option<u8> {
    if let Some(idx) = line.find(marker) {
        let before = &line[..idx];
        if let Some(d) = before.chars().rev().find(|c| c.is_ascii_digit()) {
            let ch = d.to_digit(10).unwrap() as u8;
            if (1..=4).contains(&ch) {
                return Some(ch);
            }
        }
        // `:waveform:data? 1` — number after the marker.
        if let Some(rest) = line[idx + marker.len()..].trim().chars().next() {
            if let Some(ch) = rest.to_digit(10) {
                let ch = ch as u8;
                if (1..=4).contains(&ch) {
                    return Some(ch);
                }
            }
        }
    }
    None
}

fn waveform(cfg: &MockConfig, ch: u8) -> Vec<f64> {
    let amp = 1.0 / ch as f64;
    let freq = cfg.base_freq * ch as f64;
    let phase = 0.1 * ch as f64;
    (0..cfg.n_samples)
        .map(|i| amp * (2.0 * PI * freq * i as f64 / cfg.sample_rate + phase).sin())
        .collect()
}

impl MockScope {
    /// Start a mock with default settings (RIGOL IDN, 1024 samples,
    /// channel 1 active, 100 Hz base tone at 250 kS/s).
    pub async fn start() -> MockScope {
        MockScope::builder().build().await
    }

    pub fn builder() -> MockScopeBuilder {
        MockScopeBuilder::default()
    }

    pub fn addr(&self) -> &str {
        &self.addr
    }
    pub fn port(&self) -> u16 {
        self.port
    }
    pub fn endpoint(&self) -> String {
        format!("{}:{}", self.addr, self.port)
    }

    /// Stop the accept loop.
    pub fn shutdown(&self) {
        self.handle.abort();
    }
}
