//! Process logging. An embedding application's existing Rust logger takes
//! precedence. Detailed event tracing remains opt-in and has its own sink.

use std::backtrace::Backtrace;
use std::cell::Cell;
use std::io::Write;
use std::{panic, thread};

use log::{Level, Log, Metadata, Record};

pub(crate) fn environment_flag(name: &str) -> bool {
    std::env::var_os(name).is_some_and(|value| value == "1")
}

fn builder(default: &str) -> env_logger::Builder {
    env_logger::Builder::from_env(env_logger::Env::new().filter_or("QIMGV_RUST_LOG", default))
}

pub(crate) fn install() {
    static ONCE: std::sync::Once = std::sync::Once::new();
    ONCE.call_once(|| {
        let _ = builder("warn").try_init();
    });
}

struct AppLogger<F> {
    filter: env_logger::Logger,
    sink: F,
}

thread_local! {
    static IN_LOG: Cell<bool> = const { Cell::new(false) };
}

struct LogGuard;

impl Drop for LogGuard {
    fn drop(&mut self) {
        IN_LOG.set(false);
    }
}

impl<F: Fn(Level, &str, &str) + Send + Sync> Log for AppLogger<F> {
    fn enabled(&self, metadata: &Metadata<'_>) -> bool {
        self.filter.enabled(metadata)
    }

    fn log(&self, record: &Record<'_>) {
        if !self.enabled(record.metadata()) {
            return;
        }
        if IN_LOG.replace(true) {
            // Don't call a recursive Display implementation or re-enter the sink.
            let _ = writeln!(
                std::io::stderr(),
                "[{}] recursive Rust log",
                record.target()
            );
            return;
        }
        let _guard = LogGuard;
        let message = record.args().to_string();
        // Apply optional /message filters to the rendered text so even a
        // stateful Display implementation runs just once.
        if self.filter.matches(
            &Record::builder()
                .metadata(record.metadata().clone())
                .args(format_args!("{message}"))
                .build(),
        ) {
            (self.sink)(record.level(), record.target(), &message);
        }
    }

    fn flush(&self) {}
}

/// Installs a process-lifetime, synchronous sink before engine startup. The
/// callback may run on any thread, including in a panic hook, and must not panic.
/// Returns false when the process already has a logger.
pub fn install_log_sink(sink: impl Fn(Level, &str, &str) + Send + Sync + 'static) -> bool {
    if thread::panicking() {
        return false; // Changing panic hooks during unwinding would panic.
    }
    let default = if environment_flag("QIMGV_DEBUG") {
        "warn,qimgv_engine=debug"
    } else {
        "warn"
    };
    let filter = builder(default).build();
    let max_level = filter.filter();
    if log::set_boxed_logger(Box::new(AppLogger { filter, sink })).is_err() {
        return false;
    }
    log::set_max_level(max_level);
    let backtrace = std::env::var_os("RUST_BACKTRACE").is_some_and(|v| v != "0" && !v.is_empty());
    let previous = panic::take_hook();
    panic::set_hook(Box::new(move |info| {
        if !IN_LOG.get() && log::log_enabled!(target: PANIC_TARGET, Level::Error) {
            let thread = thread::current();
            let name = thread.name().unwrap_or("<unnamed>");
            let reason = info.payload_as_str().unwrap_or("<non-string payload>");
            let location = info
                .location()
                .map_or_else(|| "<unknown>".into(), |l| l.to_string());
            let report = PanicReport {
                message: format!(
                    "thread '{name}' {:?} panicked at {location}: {reason}",
                    thread.id()
                ),
                backtrace: backtrace.then(Backtrace::force_capture),
            };
            if DEFER_PANIC.get() {
                PENDING_PANIC.set(Some(report));
            } else {
                report.emit();
            }
        }
        previous(info);
    }));
    true
}

const PANIC_TARGET: &str = "qimgv_engine::panic";

struct PanicReport {
    message: String,
    backtrace: Option<Backtrace>,
}

impl PanicReport {
    fn emit(self) {
        if let Some(trace) = self.backtrace {
            log::error!(target: PANIC_TARGET, "{}\nstack backtrace:\n{trace}", self.message);
        } else {
            log::error!(target: PANIC_TARGET, "{}", self.message);
        }
    }
}

// A panic hook runs *before* unwinding releases a listing lock. Capture the
// stack there, but symbolize it and call the application only after unlocking.
thread_local! {
    static DEFER_PANIC: Cell<bool> = const { Cell::new(false) };
    static PENDING_PANIC: Cell<Option<PanicReport>> = const { Cell::new(None) };
}

pub(crate) struct DeferPanic(bool);

impl DeferPanic {
    pub(crate) fn before_lock() -> Self {
        Self(DEFER_PANIC.replace(true))
    }
}

impl Drop for DeferPanic {
    fn drop(&mut self) {
        DEFER_PANIC.set(self.0);
        if !self.0
            && let Some(report) = PENDING_PANIC.take()
        {
            report.emit();
        }
    }
}

#[cfg(test)]
mod tests {
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::{Arc, Mutex};

    use super::*;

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
                .env("RUST_LOG", "trace")
                .env("QIMGV_DEBUG", "1")
                .env_remove("QIMGV_RUST_LOG")
                .output()
                .unwrap();
            assert!(output.status.success(), "{output:?}");
            let stderr = String::from_utf8_lossy(&output.stderr);
            assert!(stderr.contains("engine warning outlet contract"));
            assert!(stderr.contains("standalone panic"));
            assert!(!stderr.contains(PANIC_TARGET));
            return;
        }
        install();
        assert!(log::log_enabled!(Level::Warn));
        assert!(!log::log_enabled!(Level::Debug));
        assert!(!install_log_sink(|_, _, _| unreachable!()));
        let _ = panic::catch_unwind(|| panic!("standalone panic"));
        log::warn!("engine warning outlet contract");
    }

    #[test]
    fn app_logger_contract() {
        // Isolate the process logger, panic hook and environment for each case.
        let Ok(case) = std::env::var("QIMGV_APP_LOG_CHILD") else {
            for (case, debug, filter) in [
                ("default", "0", None),
                ("debug", "1", None),
                ("override", "1", Some("error,qimgv_engine::scan=trace")),
                ("off", "1", Some("off")),
            ] {
                let mut child = std::process::Command::new(std::env::current_exe().unwrap());
                child
                    .args([
                        "--exact",
                        "logging::tests::app_logger_contract",
                        "--nocapture",
                    ])
                    .env("QIMGV_APP_LOG_CHILD", case)
                    .env("QIMGV_DEBUG", debug)
                    .env("RUST_LOG", "trace")
                    .env("RUST_BACKTRACE", if case == "debug" { "1" } else { "0" })
                    .env_remove("QIMGV_RUST_LOG");
                if let Some(filter) = filter {
                    child.env("QIMGV_RUST_LOG", filter);
                }
                let output = child.output().unwrap();
                assert!(output.status.success(), "{case}: {output:?}");
            }
            return;
        };

        static PREVIOUS: AtomicUsize = AtomicUsize::new(0);
        let original = panic::take_hook();
        panic::set_hook(Box::new(move |info| {
            PREVIOUS.fetch_add(1, Ordering::Relaxed);
            original(info);
        }));
        let records = Arc::new(Mutex::new(Vec::new()));
        let sink = Arc::clone(&records);
        assert!(install_log_sink(move |level, target, message| {
            sink.lock()
                .unwrap()
                .push((level, target.to_owned(), message.to_owned()));
            log::error!("recursive call");
        }));
        install();
        assert!(!install_log_sink(|_, _, _| unreachable!()));
        assert_eq!(
            log::log_enabled!(Level::Warn),
            matches!(case.as_str(), "default" | "debug")
        );
        assert_eq!(log::log_enabled!(Level::Debug), case == "debug");
        assert_eq!(
            log::log_enabled!(target: "qimgv_engine::scan", Level::Trace),
            case == "override"
        );

        let formats = Cell::new(0);
        let message = std::fmt::from_fn(|f| {
            formats.set(formats.get() + 1);
            f.write_str("目录")
        });
        log::info!(target: "dependency", "{message}");
        assert_eq!(formats.get(), 0);
        log::error!("{message}");
        assert_eq!(formats.get(), usize::from(case != "off"));

        {
            let _defer = DeferPanic::before_lock();
            let _ = panic::catch_unwind(|| panic!("panic contract"));
            assert_eq!(records.lock().unwrap().len(), usize::from(case != "off"));
        }
        assert_eq!(PREVIOUS.load(Ordering::Relaxed), 1);
        let records = records.lock().unwrap().clone();
        if case == "off" {
            assert!(records.is_empty());
            return;
        }
        assert_eq!(records.len(), 2);
        assert_eq!(records[0].2, "目录");
        let (level, target, report) = &records[1];
        assert_eq!(*level, Level::Error);
        assert_eq!(target, PANIC_TARGET);
        assert!(report.contains("app_logger_contract"));
        assert!(report.contains("logging.rs:"));
        assert!(report.contains("panic contract"));
        assert_eq!(report.contains("stack backtrace:"), case == "debug");
    }
}
