#![cfg(feature = "native")]

use std::path::PathBuf;
use std::sync::Mutex;

use da_collector::{source, Collector, Event, EventKind, Options};

use crate::engine::analyze::{
    Collected, DriverBinding, DriverSource, LogRecord, ModuleInfo, SourceKey,
};
use crate::engine::error::LabError;

/// Linux source backed by the native C collector. Each [`SourceKey`] maps to
/// one collector bitmask, and returned [`Event`]s are translated straight
/// into the engine's typed records without a text-parsing round trip.
///
/// When replaying or dumping, the whole event stream is captured in a single
/// C context and cached, then filtered per source key. Live collection keeps
/// one context per source so a failing collector is reported individually.
#[derive(Debug)]
pub struct NativeLinuxSource {
    host: String,
    replay: Option<PathBuf>,
    dump: Option<PathBuf>,
    cache: Mutex<Option<Vec<Event>>>,
}

impl NativeLinuxSource {
    pub fn new(host: impl Into<String>) -> Self {
        Self::with_paths(host, None, None)
    }

    pub fn with_paths(
        host: impl Into<String>,
        replay: Option<PathBuf>,
        dump: Option<PathBuf>,
    ) -> Self {
        Self {
            host: host.into(),
            replay,
            dump,
            cache: Mutex::new(None),
        }
    }

    fn source_bit(key: SourceKey) -> u32 {
        match key {
            SourceKey::Modules => source::PROC,
            SourceKey::UsbDevices => source::SYSFS_USB,
            SourceKey::PciDevices => source::SYSFS_PCI,
            SourceKey::KernelLog => source::KMSG,
        }
    }

    fn options_for(key: SourceKey) -> Options {
        Options {
            sources: Self::source_bit(key),
            ..Options::default()
        }
    }

    fn drain(mut collector: Collector) -> Result<Vec<Event>, LabError> {
        let mut events = Vec::new();
        let mut failure = None;
        loop {
            match collector.next_event() {
                Ok(Some(event)) => events.push(event),
                Ok(None) => break,
                Err(err) => {
                    failure = Some(err);
                    break;
                }
            }
        }
        // A source is only unavailable when it yielded nothing at all. A
        // trailing error after partial output is treated as a short read.
        if events.is_empty() {
            if let Some(err) = failure {
                return Err(LabError::Analyze(format!("native collector: {err}")));
            }
        }
        Ok(events)
    }

    fn live_events(&self, key: SourceKey) -> Result<Vec<Event>, LabError> {
        let collector = Collector::open(&Self::options_for(key))
            .map_err(|e| LabError::Analyze(format!("native collector: {e}")))?;
        Self::drain(collector)
    }

    fn cached_events(&self) -> Result<(), LabError> {
        let mut guard = self
            .cache
            .lock()
            .map_err(|_| LabError::Analyze("native collector cache poisoned".into()))?;
        if guard.is_some() {
            return Ok(());
        }
        let options = if let Some(replay) = &self.replay {
            Options {
                replay: Some(replay.clone()),
                ..Options::default()
            }
        } else {
            Options {
                sources: source::PROC | source::SYSFS_USB | source::SYSFS_PCI | source::KMSG,
                dump: self.dump.clone(),
                ..Options::default()
            }
        };
        let collector = Collector::open(&options)
            .map_err(|e| LabError::Analyze(format!("native collector: {e}")))?;
        *guard = Some(Self::drain(collector)?);
        Ok(())
    }

    fn map_events(key: SourceKey, events: &[Event]) -> Collected {
        match key {
            SourceKey::Modules => {
                Collected::Modules(events.iter().filter_map(module_from_event).collect())
            }
            SourceKey::UsbDevices => {
                Collected::Usb(events.iter().filter_map(usb_from_event).collect())
            }
            SourceKey::PciDevices => {
                Collected::Pci(events.iter().filter_map(pci_from_event).collect())
            }
            SourceKey::KernelLog => {
                Collected::KernelLog(events.iter().filter_map(log_from_event).collect())
            }
        }
    }

    fn collect_one(key: SourceKey, events: &[Event]) -> Result<Collected, LabError> {
        let bit = Self::source_bit(key) as u16;
        if let Some(error) = events
            .iter()
            .find(|event| event.kind == EventKind::SourceError && event.source_raw == bit)
        {
            let message = match error.str(1) {
                "" => error.str(0),
                message => message,
            };
            return Err(LabError::Analyze(format!("native collector: {message}")));
        }
        Ok(Self::map_events(key, events))
    }
}

impl DriverSource for NativeLinuxSource {
    fn host(&self) -> &str {
        &self.host
    }

    fn collect(&self, key: SourceKey) -> Result<Collected, LabError> {
        if self.replay.is_some() || self.dump.is_some() {
            self.cached_events()?;
            let guard = self
                .cache
                .lock()
                .map_err(|_| LabError::Analyze("native collector cache poisoned".into()))?;
            let events = guard.as_deref().unwrap_or(&[]);
            return Self::collect_one(key, events);
        }
        let events = self.live_events(key)?;
        Self::collect_one(key, &events)
    }
}

fn non_empty(value: &str) -> Option<String> {
    (!value.is_empty()).then(|| value.to_string())
}

fn module_from_event(event: &Event) -> Option<ModuleInfo> {
    if event.kind != EventKind::Module {
        return None;
    }
    let used_by = event
        .str(1)
        .split(',')
        .map(str::trim)
        .filter(|name| !name.is_empty())
        .map(str::to_string)
        .collect();
    Some(ModuleInfo {
        name: event.str(0).to_string(),
        size: event.nums[0],
        refs: u32::try_from(event.nums[1]).unwrap_or(u32::MAX),
        used_by,
    })
}

fn usb_from_event(event: &Event) -> Option<DriverBinding> {
    if event.kind != EventKind::UsbDevice {
        return None;
    }
    let driver = match event.str(2) {
        "" => "unknown",
        driver => driver,
    };
    let bus = match event.str(1) {
        "" => "usb",
        bus => bus,
    };
    Some(DriverBinding {
        object: event.str(0).to_string(),
        bus: bus.to_string(),
        class: "usb".to_string(),
        driver: driver.to_string(),
        vendor_id: non_empty(event.str(3)),
        product_id: non_empty(event.str(4)),
        product_name: non_empty(event.str(5)),
    })
}

fn pci_from_event(event: &Event) -> Option<DriverBinding> {
    if event.kind != EventKind::PciDevice {
        return None;
    }
    let driver = match event.str(2) {
        "" => "unknown",
        driver => driver,
    };
    let bus = match event.str(1) {
        "" => "pci",
        bus => bus,
    };
    let class = match (event.str(5), event.str(6)) {
        ("", "") => "pci",
        ("", class_id) => class_id,
        (class_name, _) => class_name,
    };
    Some(DriverBinding {
        object: event.str(0).to_string(),
        bus: bus.to_string(),
        class: class.to_string(),
        driver: driver.to_string(),
        vendor_id: non_empty(event.str(3)),
        product_id: non_empty(event.str(4)),
        product_name: None,
    })
}

fn log_from_event(event: &Event) -> Option<LogRecord> {
    if event.kind != EventKind::KernelLog {
        return None;
    }
    let subsystem = match event.str(1) {
        "" => "kernel",
        subsystem => subsystem,
    };
    let process = match event.str(3) {
        "" => "kernel",
        process => process,
    };
    let category = match event.str(2) {
        "" => "kmsg",
        category => category,
    };
    Some(LogRecord {
        timestamp: format_utc(event.ts_ns),
        process: process.to_string(),
        subsystem: subsystem.to_string(),
        category: category.to_string(),
        message: event.str(0).to_string(),
    })
}

/// Format nanoseconds since the Unix epoch as a UTC RFC 3339 timestamp.
fn format_utc(ts_ns: i64) -> String {
    if ts_ns <= 0 {
        return String::new();
    }
    let secs = ts_ns / 1_000_000_000;
    let nanos = (ts_ns % 1_000_000_000) as u32;
    let days = secs.div_euclid(86_400);
    let rem = secs.rem_euclid(86_400);
    let (hour, minute, second) = (
        (rem / 3600) as u32,
        ((rem % 3600) / 60) as u32,
        (rem % 60) as u32,
    );

    // Howard Hinnant's civil-from-days algorithm.
    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1_460 + doe / 36_524 - doe / 146_096) / 365;
    let year = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = if month <= 2 { year + 1 } else { year };

    if nanos == 0 {
        format!("{year:04}-{month:02}-{day:02}T{hour:02}:{minute:02}:{second:02}Z")
    } else {
        format!("{year:04}-{month:02}-{day:02}T{hour:02}:{minute:02}:{second:02}.{nanos:09}Z")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn event(kind: EventKind, strings: [&str; 8], nums: [u64; 3]) -> Event {
        Event {
            kind,
            source: da_collector::EventSource::Sysfs,
            source_raw: 0,
            flags: 0,
            ts_ns: 0,
            cpu: 0,
            pid: 0,
            nums,
            strings: strings.map(str::to_string),
            blob: Vec::new(),
        }
    }

    #[test]
    fn maps_module_event_to_typed_record() {
        let ev = event(
            EventKind::Module,
            ["usbcore", "xhci_hcd,i2c_i801", "", "", "", "", "", ""],
            [356_352, 2, 0],
        );
        let module = module_from_event(&ev).unwrap();
        assert_eq!(module.name, "usbcore");
        assert_eq!(module.size, 356_352);
        assert_eq!(module.refs, 2);
        assert_eq!(module.used_by, vec!["xhci_hcd", "i2c_i801"]);
        assert!(usb_from_event(&ev).is_none());
    }

    #[test]
    fn maps_pci_event_and_flags_missing_driver() {
        let bound = event(
            EventKind::PciDevice,
            [
                "0000:00:14.0",
                "pci",
                "xhci_hcd",
                "0x8086",
                "0x9ded",
                "serial bus controller",
                "0x0c0330",
                "",
            ],
            [0, 0, 0x70],
        );
        let binding = pci_from_event(&bound).unwrap();
        assert_eq!(binding.bus, "pci");
        assert_eq!(binding.class, "serial bus controller");
        assert_eq!(binding.driver, "xhci_hcd");
        assert_eq!(binding.vendor_id.as_deref(), Some("0x8086"));

        let unbound = event(
            EventKind::PciDevice,
            [
                "0000:01:00.0",
                "pci",
                "",
                "0x10de",
                "0x1f91",
                "",
                "0x030000",
                "",
            ],
            [0, 1, 0],
        );
        let binding = pci_from_event(&unbound).unwrap();
        assert_eq!(binding.driver, "unknown");
        assert_eq!(binding.class, "0x030000");
    }

    #[test]
    fn maps_kernel_log_and_formats_timestamp() {
        let mut ev = event(
            EventKind::KernelLog,
            [
                "usb 1-1: driver failed to bind",
                "usb",
                "kmsg",
                "kernel",
                "",
                "",
                "",
                "",
            ],
            [4, 42, 0],
        );
        ev.ts_ns = 1_700_000_000_123_456_789;
        let log = log_from_event(&ev).unwrap();
        assert_eq!(log.timestamp, "2023-11-14T22:13:20.123456789Z");
        assert_eq!(log.subsystem, "usb");
        assert_eq!(log.process, "kernel");
        assert_eq!(log.message, "usb 1-1: driver failed to bind");
    }

    #[test]
    fn formats_whole_second_timestamps() {
        assert_eq!(format_utc(0), "");
        assert_eq!(
            format_utc(1_700_000_000_000_000_000),
            "2023-11-14T22:13:20Z"
        );
    }

    #[test]
    fn source_error_event_is_reported_per_source() {
        let mut error = event(
            EventKind::SourceError,
            [
                "kernel_log",
                "kernel_log: Permission denied",
                "",
                "",
                "",
                "",
                "",
                "",
            ],
            [0, 0, 0],
        );
        error.source_raw = source::KMSG as u16;
        let events = vec![error];
        assert!(NativeLinuxSource::collect_one(SourceKey::KernelLog, &events).is_err());
        // An unrelated source is not affected by this error event.
        assert!(NativeLinuxSource::collect_one(SourceKey::Modules, &events).is_ok());
    }

    fn push_str(buf: &mut Vec<u8>, value: Option<&str>) {
        match value {
            Some(value) => {
                buf.extend_from_slice(&(value.len() as u32).to_ne_bytes());
                buf.extend_from_slice(value.as_bytes());
            }
            None => buf.extend_from_slice(&u32::MAX.to_ne_bytes()),
        }
    }

    fn push_record(
        buf: &mut Vec<u8>,
        kind: u16,
        source_bits: u16,
        nums: [u64; 3],
        strings: [Option<&str>; 8],
    ) {
        buf.extend_from_slice(&kind.to_ne_bytes());
        buf.extend_from_slice(&source_bits.to_ne_bytes());
        buf.extend_from_slice(&0u16.to_ne_bytes()); // flags
        buf.extend_from_slice(&0u16.to_ne_bytes()); // reserved
        buf.extend_from_slice(&0i64.to_ne_bytes()); // ts_ns
        buf.extend_from_slice(&0u32.to_ne_bytes()); // cpu
        buf.extend_from_slice(&0u32.to_ne_bytes()); // pid
        for n in nums {
            buf.extend_from_slice(&n.to_ne_bytes());
        }
        buf.extend_from_slice(&0u64.to_ne_bytes()); // blob_len
        for s in strings {
            push_str(buf, s);
        }
    }

    #[test]
    fn replays_event_dump_into_typed_records() {
        let mut buf = Vec::new();
        buf.extend_from_slice(b"DADUMP01");
        buf.extend_from_slice(&1u32.to_ne_bytes()); // format version
        buf.extend_from_slice(&3u32.to_ne_bytes()); // record count
        push_record(
            &mut buf,
            da_collector::ffi::da_event_kind_DA_EV_MODULE as u16,
            source::PROC as u16,
            [356_352, 1, 0],
            [
                Some("usbcore"),
                Some("xhci_hcd"),
                None,
                None,
                None,
                None,
                None,
                None,
            ],
        );
        push_record(
            &mut buf,
            da_collector::ffi::da_event_kind_DA_EV_USB_DEVICE as u16,
            source::SYSFS as u16,
            [1, 3, 0],
            [
                Some("1-1"),
                Some("usb"),
                Some("usb-storage"),
                Some("0781"),
                Some("5567"),
                Some("Cruzer"),
                Some("SanDisk"),
                None,
            ],
        );
        push_record(
            &mut buf,
            da_collector::ffi::da_event_kind_DA_EV_SOURCE_ERROR as u16,
            source::KMSG as u16,
            [0, 0, 0],
            [
                Some("kernel_log"),
                Some("kernel_log: Permission denied"),
                None,
                None,
                None,
                None,
                None,
                None,
            ],
        );

        let path =
            std::env::temp_dir().join(format!("driveranalyzer-replay-{}.bin", std::process::id()));
        std::fs::write(&path, &buf).unwrap();
        let native = NativeLinuxSource::with_paths("replay-host", Some(path.clone()), None);

        let Collected::Modules(modules) = native.collect(SourceKey::Modules).unwrap() else {
            panic!("expected modules");
        };
        assert_eq!(modules.len(), 1);
        assert_eq!(modules[0].name, "usbcore");
        assert_eq!(modules[0].size, 356_352);
        assert_eq!(modules[0].used_by, vec!["xhci_hcd"]);

        let Collected::Usb(usb) = native.collect(SourceKey::UsbDevices).unwrap() else {
            panic!("expected usb bindings");
        };
        assert_eq!(usb.len(), 1);
        assert_eq!(usb[0].object, "1-1");
        assert_eq!(usb[0].driver, "usb-storage");
        assert_eq!(usb[0].vendor_id.as_deref(), Some("0781"));
        assert_eq!(usb[0].product_name.as_deref(), Some("Cruzer"));

        // The recorded source failure is replayed as a real error.
        assert!(native.collect(SourceKey::KernelLog).is_err());

        // The stream is cached, so replay keeps working after the file is gone.
        std::fs::remove_file(&path).ok();
        let Collected::Modules(modules) = native.collect(SourceKey::Modules).unwrap() else {
            panic!("expected cached modules");
        };
        assert_eq!(modules.len(), 1);
    }
}
