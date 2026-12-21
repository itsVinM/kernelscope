//! Safe Rust wrapper over the C driveranalyzer collector ABI.
//!
//! The C layer owns the Linux kernel boundary (sysfs, procfs, `/dev/kmsg`,
//! netlink uevents, libudev, eBPF) and hands back a flat, borrowed event
//! stream. This crate copies each event into owned Rust values so nothing
//! outlives the `da_next()` call that produced it.

use std::ffi::{CStr, CString};
use std::fmt;
use std::mem::MaybeUninit;
use std::path::{Path, PathBuf};
use std::ptr;

pub use da_collector_sys as ffi;

/// Source bitmask constants for [`Options::sources`].
pub mod source {
    use super::ffi;
    pub const PROC: u32 = ffi::DA_SRC_PROC;
    pub const SYSFS: u32 = ffi::DA_SRC_SYSFS;
    pub const KMSG: u32 = ffi::DA_SRC_KMSG;
    pub const NETLINK: u32 = ffi::DA_SRC_NETLINK;
    pub const UDEV: u32 = ffi::DA_SRC_UDEV;
    pub const EBPF: u32 = ffi::DA_SRC_EBPF;
    pub const SYSFS_USB: u32 = ffi::DA_SRC_SYSFS_USB;
    pub const SYSFS_PCI: u32 = ffi::DA_SRC_SYSFS_PCI;
    pub const ALL: u32 = ffi::DA_SRC_ALL;
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EventKind {
    Module,
    UsbDevice,
    PciDevice,
    KernelLog,
    Uevent,
    ProbeFailure,
    LockContention,
    ModuleLoad,
    SourceError,
    Unknown,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EventSource {
    Proc,
    Sysfs,
    Kmsg,
    Netlink,
    Udev,
    Ebpf,
    Unknown,
}

/// One owned collector event, copied out of the C ABI.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Event {
    pub kind: EventKind,
    pub source: EventSource,
    /// Raw `DA_SRC_*` bit from the C ABI (keeps sub-sources like
    /// `SYSFS_USB`/`SYSFS_PCI` distinguishable).
    pub source_raw: u16,
    pub flags: u16,
    /// Wall-clock nanoseconds since the Unix epoch, or 0 if unknown.
    pub ts_ns: i64,
    pub cpu: u32,
    pub pid: u32,
    pub nums: [u64; 3],
    /// Positional string slots; see `c/include/da_collector.h`.
    pub strings: [String; 8],
    pub blob: Vec<u8>,
}

impl Event {
    /// Convenience accessor for a positional string slot.
    pub fn str(&self, index: usize) -> &str {
        self.strings.get(index).map(String::as_str).unwrap_or("")
    }

    fn from_raw(raw: &ffi::da_event) -> Self {
        let strings = std::array::from_fn(|i| copy_str(&raw.s[i]));
        let blob = if raw.blob.is_null() || raw.blob_len == 0 {
            Vec::new()
        } else {
            // Safety: the C collector guarantees `blob` is valid for
            // `blob_len` bytes until the next `da_next()` call, and we copy
            // immediately while still inside that window.
            unsafe { std::slice::from_raw_parts(raw.blob, raw.blob_len) }.to_vec()
        };
        Self {
            kind: kind_from_raw(raw.kind),
            source: source_from_raw(raw.source),
            source_raw: raw.source,
            flags: raw.flags,
            ts_ns: raw.ts_ns,
            cpu: raw.cpu,
            pid: raw.pid,
            nums: [raw.n0, raw.n1, raw.n2],
            strings,
            blob,
        }
    }
}

fn copy_str(s: &ffi::da_str) -> String {
    if s.ptr.is_null() || s.len == 0 {
        return String::new();
    }
    // Safety: `ptr`/`len` describe a live C string slice until the next call.
    let bytes = unsafe { std::slice::from_raw_parts(s.ptr as *const u8, s.len) };
    String::from_utf8_lossy(bytes).into_owned()
}

fn kind_from_raw(kind: u16) -> EventKind {
    let kind = kind as u32;
    if kind == ffi::da_event_kind_DA_EV_MODULE {
        EventKind::Module
    } else if kind == ffi::da_event_kind_DA_EV_USB_DEVICE {
        EventKind::UsbDevice
    } else if kind == ffi::da_event_kind_DA_EV_PCI_DEVICE {
        EventKind::PciDevice
    } else if kind == ffi::da_event_kind_DA_EV_KERNEL_LOG {
        EventKind::KernelLog
    } else if kind == ffi::da_event_kind_DA_EV_UEVENT {
        EventKind::Uevent
    } else if kind == ffi::da_event_kind_DA_EV_PROBE_FAILURE {
        EventKind::ProbeFailure
    } else if kind == ffi::da_event_kind_DA_EV_LOCK_CONTENTION {
        EventKind::LockContention
    } else if kind == ffi::da_event_kind_DA_EV_MODULE_LOAD {
        EventKind::ModuleLoad
    } else if kind == ffi::da_event_kind_DA_EV_SOURCE_ERROR {
        EventKind::SourceError
    } else {
        EventKind::Unknown
    }
}

fn source_from_raw(source: u16) -> EventSource {
    let source = source as u32;
    if source == ffi::DA_SRC_PROC {
        EventSource::Proc
    } else if source == ffi::DA_SRC_SYSFS {
        EventSource::Sysfs
    } else if source == ffi::DA_SRC_KMSG {
        EventSource::Kmsg
    } else if source == ffi::DA_SRC_NETLINK {
        EventSource::Netlink
    } else if source == ffi::DA_SRC_UDEV {
        EventSource::Udev
    } else if source == ffi::DA_SRC_EBPF {
        EventSource::Ebpf
    } else {
        EventSource::Unknown
    }
}

#[derive(Debug, Clone, Default)]
pub struct Options {
    /// Bitmask of [`source`] constants. Zero means all sources.
    pub sources: u32,
    /// Replay a recorded dump instead of collecting live.
    pub replay: Option<PathBuf>,
    /// Write collected events to a dump for later unprivileged replay.
    pub dump: Option<PathBuf>,
    /// Per-collector record cap; zero uses the collector default.
    pub max_records: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    InvalidPath(String),
    Open(String),
    Collect { errno: i32, message: String },
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::InvalidPath(path) => write!(f, "invalid path '{path}'"),
            Self::Open(message) => write!(f, "failed to open collector: {message}"),
            Self::Collect { errno, message } => {
                if message.is_empty() {
                    write!(f, "collector error (errno {errno})")
                } else {
                    write!(f, "collector error (errno {errno}): {message}")
                }
            }
        }
    }
}

impl std::error::Error for Error {}

fn c_path(path: &Path) -> Result<CString, Error> {
    CString::new(path.to_string_lossy().as_bytes())
        .map_err(|_| Error::InvalidPath(path.display().to_string()))
}

/// Handle to the C collector. Yields owned [`Event`]s and releases the C
/// context on drop.
#[derive(Debug)]
pub struct Collector {
    ctx: *mut ffi::da_ctx,
    finished: bool,
}

// The C context is not shared between threads; ownership can move.
unsafe impl Send for Collector {}

impl Collector {
    pub fn open(opts: &Options) -> Result<Self, Error> {
        let replay = opts.replay.as_ref().map(|p| c_path(p)).transpose()?;
        let dump = opts.dump.as_ref().map(|p| c_path(p)).transpose()?;
        let c_opts = ffi::da_options {
            abi_version: ffi::DA_ABI_VERSION,
            sources: opts.sources,
            replay_path: replay.as_ref().map_or(ptr::null(), |p| p.as_ptr()),
            dump_path: dump.as_ref().map_or(ptr::null(), |p| p.as_ptr()),
            max_records: opts.max_records,
        };
        let ctx = unsafe { ffi::da_open(&c_opts) };
        if ctx.is_null() {
            return Err(Error::Open("da_open returned null".into()));
        }
        Ok(Self {
            ctx,
            finished: false,
        })
    }

    /// Collector library version reported by the C layer.
    pub fn version() -> &'static str {
        // Safety: da_version() returns a pointer to a static string literal.
        unsafe { CStr::from_ptr(ffi::da_version()) }
            .to_str()
            .unwrap_or("unknown")
    }

    pub fn abi_version() -> u32 {
        unsafe { ffi::da_abi_version() }
    }

    pub fn event_size() -> usize {
        unsafe { ffi::da_event_size() }
    }

    pub fn event_align() -> usize {
        unsafe { ffi::da_event_align() }
    }

    /// Pull the next event, copying it into owned Rust memory.
    pub fn next_event(&mut self) -> Result<Option<Event>, Error> {
        if self.finished {
            return Ok(None);
        }
        let mut raw = MaybeUninit::<ffi::da_event>::zeroed();
        let rc = unsafe { ffi::da_next(self.ctx, raw.as_mut_ptr()) };
        if rc == ffi::DA_OK as i32 {
            // Safety: DA_OK means da_next initialized the whole struct.
            let raw = unsafe { raw.assume_init() };
            return Ok(Some(Event::from_raw(&raw)));
        }
        if rc == ffi::DA_EOF as i32 {
            self.finished = true;
            return Ok(None);
        }
        self.finished = true;
        let errno = unsafe { ffi::da_errno(self.ctx) };
        let message = unsafe { CStr::from_ptr(ffi::da_errmsg(self.ctx)) }
            .to_string_lossy()
            .into_owned();
        Err(Error::Collect { errno, message })
    }
}

impl Iterator for Collector {
    type Item = Result<Event, Error>;

    fn next(&mut self) -> Option<Self::Item> {
        match self.next_event() {
            Ok(Some(event)) => Some(Ok(event)),
            Ok(None) => None,
            Err(err) => Some(Err(err)),
        }
    }
}

impl Drop for Collector {
    fn drop(&mut self) {
        unsafe { ffi::da_close(self.ctx) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reports_c_abi_and_matching_layout() {
        assert_eq!(Collector::abi_version(), ffi::DA_ABI_VERSION);
        assert!(!Collector::version().is_empty());
        assert_eq!(Collector::event_size(), size_of::<ffi::da_event>());
        assert_eq!(Collector::event_align(), align_of::<ffi::da_event>());
    }

    #[test]
    fn missing_replay_is_reported_through_iterator() {
        let mut collector = Collector::open(&Options {
            // Replay a missing file so the test is portable and never touches
            // the host's device tree.
            replay: Some(PathBuf::from("/nonexistent/da-collector-dump.bin")),
            ..Options::default()
        })
        .unwrap();
        let err = collector.next().unwrap().unwrap_err();
        assert!(matches!(err, Error::Collect { .. }));
        // Iterator stops after an error instead of repeating it forever.
        assert!(collector.next().is_none());
    }
}
