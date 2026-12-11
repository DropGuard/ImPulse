//! Armed control for the sanitizer runtime.
//!
//! The deliberately racy test is ignored during ordinary runs. Miri runs it
//! explicitly and requires a data-race diagnostic.

// The unsynchronised access is the test's purpose, not a sound unsafe operation.
#![allow(clippy::undocumented_unsafe_blocks)]

use std::sync::{Arc, Barrier};

static mut COUNTER: u64 = 0;

#[inline(never)]
fn first_counter_write() {
    for _ in 0..1000 {
        unsafe { COUNTER += 1 };
    }
}

#[inline(never)]
fn second_counter_write() {
    for _ in 0..1000 {
        unsafe { COUNTER += 2 };
    }
}

#[test]
#[ignore = "its expected result IS a sanitizer report — run explicitly, see module docs"]
fn a_deliberately_unsynchronised_counter_is_reported() {
    let start = Arc::new(Barrier::new(2));
    let other_start = Arc::clone(&start);
    let h1 = std::thread::spawn(move || {
        other_start.wait();
        first_counter_write();
    });
    let h2 = std::thread::spawn(move || {
        start.wait();
        second_counter_write();
    });
    h1.join().unwrap();
    h2.join().unwrap();
}
