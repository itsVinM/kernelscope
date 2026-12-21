//! Raw FFI bindings for the C driveranalyzer collector (`c/`).
//!
//! Prefer the safe wrapper in `da-collector`. This crate exists so the C ABI
//! can be inspected, tested for layout, and consumed by other toolchains.

#![allow(
    non_camel_case_types,
    non_upper_case_globals,
    non_snake_case,
    dead_code
)]

include!(concat!(env!("OUT_DIR"), "/bindings.rs"));

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn c_and_rust_agree_on_event_layout() {
        assert_eq!(
            size_of::<da_event>(),
            unsafe { da_event_size() },
            "da_event size drifted from the C header"
        );
        assert_eq!(
            align_of::<da_event>(),
            unsafe { da_event_align() },
            "da_event alignment drifted from the C header"
        );
    }

    #[test]
    fn abi_version_is_exposed() {
        assert_eq!(unsafe { da_abi_version() }, DA_ABI_VERSION);
        assert!(!unsafe { std::ffi::CStr::from_ptr(da_version()) }
            .to_string_lossy()
            .is_empty());
    }
}
