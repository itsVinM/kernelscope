pub mod engine;
pub mod signal;

pub use engine::oscilloscope::{Oscilloscope, ScopeError};
pub use signal::{
    apply_filter, apply_window, compute_stats, cross_correlation, fft_analysis, psd, thd,
};
