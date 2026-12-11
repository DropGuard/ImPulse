use std::time::{SystemTime, UNIX_EPOCH};

/// Convert a filesystem timestamp to the signed millisecond wire value used by
/// listings and mutation events. Times before the Unix epoch retain the old
/// zero-on-error behavior of the engine's wire format.
pub fn mtime_ms(t: SystemTime) -> i64 {
    t.duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0)
}
