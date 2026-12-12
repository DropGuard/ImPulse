//! Default warning outlet for the standalone engine and its C ABI consumers.
//! An embedding application's existing Rust logger takes precedence. Detailed
//! event tracing remains opt-in and has its own sink.
pub(crate) fn install() {
    static ONCE: std::sync::Once = std::sync::Once::new();
    ONCE.call_once(|| {
        // Keep application filtering separate from other Rust programs' RUST_LOG.
        // try_init preserves an embedding application's already installed logger.
        let _ = env_logger::Builder::from_env(
            env_logger::Env::new()
                .filter("QIMGV_RUST_LOG")
                .default_filter_or("warn"),
        )
        .try_init();
    });
}

#[cfg(test)]
mod tests {
    #[test]
    fn engine_installs_a_warning_outlet() {
        if std::env::var_os("QIMGV_LOG_CONTRACT_CHILD").is_none() {
            let output = std::process::Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "logging::tests::engine_installs_a_warning_outlet",
                    "--nocapture",
                ])
                .env("QIMGV_LOG_CONTRACT_CHILD", "1")
                .env_remove("QIMGV_RUST_LOG")
                .output()
                .unwrap();
            assert!(output.status.success());
            assert!(
                String::from_utf8_lossy(&output.stderr).contains("engine warning outlet contract")
            );
            return;
        }
        super::install();
        assert!(log::log_enabled!(log::Level::Warn));
        assert!(!log::log_enabled!(log::Level::Debug));
        log::warn!("engine warning outlet contract");
    }
}
