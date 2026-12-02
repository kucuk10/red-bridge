use std::sync::{Mutex, TryLockError};
use std::time::Duration;

use log::info;
use redbridge_core::ir_signal::{classify, equivalent, nec};
use redbridge_core::{ErrorCode, IrProtocol, IrSignal, Result, Timings, fail};

use super::IrReceiver;
use crate::esp::now_us;

/// Frames shorter than this are noise (sunlight, fluorescent lamps), not a remote.
const MIN_FRAME_LENGTH: usize = 7;
/// How long to keep listening for repeats after the first frame.
const REPEAT_WINDOW_US: i64 = 400_000;
const MAX_FRAMES: u8 = 5;

pub struct Capture {
    pub signal: IrSignal,
    /// The first frame as received, for the waveform preview.
    pub frame: Timings,
    /// Frames received while the button was held.
    pub frames_seen: u8,
    /// How many of those agree with the first one.
    pub frames_matching: u8,
}

/// Records one button press: waits for a frame, then listens briefly for the repeats
/// remotes send while a button is held, to judge how clean the capture is.
/// One learn runs at a time; a second caller gets `ErrorCode::Busy`.
pub struct IrLearner {
    receiver: Mutex<IrReceiver>,
}

fn is_noise(frame: &[u16]) -> bool {
    frame.len() < MIN_FRAME_LENGTH
}

fn time_left(deadline_us: i64) -> Option<Duration> {
    let left = deadline_us - now_us();
    (left > 0).then(|| Duration::from_micros(left as u64) + Duration::from_millis(1))
}

impl IrLearner {
    pub fn new(receiver: IrReceiver) -> Self {
        Self { receiver: Mutex::new(receiver) }
    }

    pub fn learn(&self, timeout: Duration) -> Result<Capture> {
        let mut rx = match self.receiver.try_lock() {
            Ok(rx) => rx,
            Err(TryLockError::Poisoned(p)) => p.into_inner(),
            Err(TryLockError::WouldBlock) => return fail(ErrorCode::Busy, "another scan is in progress"),
        };

        rx.reset();
        let deadline = now_us() + timeout.as_micros() as i64;
        let first = loop {
            let Some(left) = time_left(deadline) else {
                rx.reset();
                return fail(ErrorCode::Timeout, "no IR signal received");
            };
            match rx.receive(left) {
                Ok(frame) if !is_noise(&frame) && !nec::is_repeat(&frame) => break frame,
                Ok(_) => {}
                Err(e) => {
                    rx.reset();
                    return Err(e);
                }
            }
        };

        let mut capture = Capture { signal: classify(&first), frame: first, frames_seen: 1, frames_matching: 1 };
        let is_nec = capture.signal.protocol == IrProtocol::Nec;
        let window_end = now_us() + REPEAT_WINDOW_US;
        while capture.frames_seen < MAX_FRAMES {
            let Some(left) = time_left(window_end) else { break };
            let Ok(frame) = rx.receive(left) else {
                break; // Timeout: the button was released.
            };
            if is_noise(&frame) {
                continue;
            }
            capture.frames_seen += 1;
            // NEC remotes send short repeat frames while held; those confirm the press.
            if equivalent(&capture.frame, &frame, 25) || (is_nec && nec::is_repeat(&frame)) {
                capture.frames_matching += 1;
            }
        }
        rx.reset();

        info!(
            "captured {} frame, {} timings, {}/{} frames match",
            if is_nec { "NEC" } else { "raw" },
            capture.frame.len(),
            capture.frames_matching,
            capture.frames_seen
        );
        Ok(capture)
    }
}
