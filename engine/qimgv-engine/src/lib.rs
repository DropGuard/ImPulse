//! qimgv-engine: UI-agnostic filesystem engine and metadata utilities for qimgv.
//!
//! Pure Rust, no Qt. Everything Qt-facing (C ABI, eventfd notification,
//! string copying) lives in `qimgv-engine-ffi`.

pub mod engine;
pub mod error;
pub mod file_ops;
pub mod filter;
mod logging;
pub mod meta;
pub mod model;
pub mod png_text;
mod protocol;
pub mod resample;
pub mod scan;
pub mod sharpen;
pub mod sort;
mod time;
pub mod trace;
#[cfg(any(target_os = "linux", windows))]
pub mod watcher;

pub use engine::{Command, Engine, EngineConfig, Event, Notify, WatchChangeKind};
pub use error::EngineError;
pub use filter::NameFilter;
pub use logging::install_log_sink;
pub use meta::{ImageFormat, MetaInfo};
pub use model::{DirectoryState, EntryData};
pub use sort::{SortMode, natural, sort_key};
