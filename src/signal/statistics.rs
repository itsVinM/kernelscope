use std::collections::HashMap;

pub fn compute_stats(samples: &[f64]) -> HashMap<String, f64> {
    let n = samples.len();
    if n == 0 {
        return HashMap::new();
    }
    let n_f = n as f64;

    // Single pass: sum, sum of squares, min, max.
    let (sum, sum_sq, min, max) = samples.iter().fold(
        (0.0, 0.0, f64::INFINITY, f64::NEG_INFINITY),
        |(s, sq, mn, mx), &v| (s + v, sq + v * v, mn.min(v), mx.max(v)),
    );

    let mean = sum / n_f;
    let variance = sum_sq / n_f - mean * mean;
    let std_dev = variance.sqrt();
    let rms = (sum_sq / n_f).sqrt();
    let crest = if rms > 0.0 { max.abs() / rms } else { 0.0 };

    // Skewness and kurtosis need the mean, so they get a second pass.
    let (skewness, kurtosis) = if std_dev > 0.0 {
        let (m3, m4) = samples.iter().fold((0.0, 0.0), |(m3, m4), &v| {
            let d = v - mean;
            (m3 + d * d * d, m4 + d * d * d * d)
        });
        let skewness = m3 / (n_f * std_dev * std_dev * std_dev);
        let kurtosis = m4 / (n_f * variance * variance) - 3.0;
        (skewness, kurtosis)
    } else {
        (0.0, -3.0)
    };

    let mut r = HashMap::with_capacity(11);
    r.insert("count".into(), n as f64);
    r.insert("mean".into(), mean);
    r.insert("std".into(), std_dev);
    r.insert("variance".into(), variance);
    r.insert("min".into(), min);
    r.insert("max".into(), max);
    r.insert("peak_to_peak".into(), max - min);
    r.insert("rms".into(), rms);
    r.insert("crest_factor".into(), crest);
    r.insert("skewness".into(), skewness);
    r.insert("kurtosis".into(), kurtosis);
    r
}

#[cfg(test)]
mod tests {
    use super::*;

    fn close(a: f64, b: f64) -> bool {
        (a - b).abs() < 1e-10
    }

    #[test]
    fn basic_stats() {
        let s = compute_stats(&[1.0, 2.0, 3.0, 4.0, 5.0]);
        assert_eq!(s["count"], 5.0);
        assert!(close(s["mean"], 3.0));
        assert!(close(s["min"], 1.0));
        assert!(close(s["max"], 5.0));
        assert!(close(s["peak_to_peak"], 4.0));
        assert!(close(s["variance"], 2.0));
    }

    #[test]
    fn empty_input() {
        let s = compute_stats(&[]);
        assert!(s.is_empty());
    }

    #[test]
    fn single_value() {
        let s = compute_stats(&[42.0]);
        assert!(close(s["mean"], 42.0));
        assert!(close(s["std"], 0.0));
        assert!(close(s["rms"], 42.0));
    }

    #[test]
    fn rms_known() {
        // [0, 1] → rms = sqrt(0.5)
        let s = compute_stats(&[0.0, 1.0]);
        assert!(close(s["rms"], (0.5_f64).sqrt()));
    }

    #[test]
    fn skewness_of_symmetric_data_is_zero() {
        let s = compute_stats(&[-2.0, -1.0, 0.0, 1.0, 2.0]);
        assert!(close(s["skewness"], 0.0));
        assert!(s["kurtosis"] < 0.0);
    }
}
