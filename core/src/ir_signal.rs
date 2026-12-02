//! IR frames, and the NEC codec.

/// IR frame as alternating mark/space durations in microseconds, starting with a mark.
/// A captured frame normally ends with a mark: the trailing space is the idle gap.
pub type Timings = Vec<u16>;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum IrProtocol {
    /// Replayed exactly as captured.
    #[default]
    Raw,
    /// Stored as a 32-bit code and re-encoded on send, which gives clean timing.
    Nec,
}

pub const DEFAULT_CARRIER_HZ: u32 = 38_000;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct IrSignal {
    pub protocol: IrProtocol,
    pub carrier_hz: u32,
    /// NEC only. Bytes in transmit order, first byte in bits 31..24: address, ~address, command, ~command.
    pub code: u32,
    /// Raw only.
    pub raw: Timings,
}

impl Default for IrSignal {
    fn default() -> Self {
        Self { protocol: IrProtocol::Raw, carrier_hz: DEFAULT_CARRIER_HZ, code: 0, raw: Vec::new() }
    }
}

impl IrSignal {
    pub fn nec(code: u32) -> Self {
        Self { protocol: IrProtocol::Nec, code, ..Self::default() }
    }

    pub fn from_raw(timings: Timings) -> Self {
        Self::from_raw_with_carrier(timings, DEFAULT_CARRIER_HZ)
    }

    pub fn from_raw_with_carrier(timings: Timings, carrier_hz: u32) -> Self {
        Self { protocol: IrProtocol::Raw, carrier_hz, code: 0, raw: timings }
    }

    /// Timings to transmit for one frame.
    pub fn timings(&self) -> Timings {
        match self.protocol {
            IrProtocol::Nec => nec::encode(self.code),
            IrProtocol::Raw => self.raw.clone(),
        }
    }
}

/// IR receiver modules stretch marks and shorten spaces by up to ~150 µs, so
/// a fixed slack is needed on top of the percentage for short pulses.
const MIN_SLACK_US: u32 = 200;

fn near(measured: u16, expected: u16, percent: u32) -> bool {
    let slack = MIN_SLACK_US.max(u32::from(expected) * percent / 100);
    u32::from(measured.abs_diff(expected)) <= slack
}

/// Decodes a captured frame as NEC when it fits, and keeps it raw otherwise.
pub fn classify(frame: &[u16]) -> IrSignal {
    match nec::decode(frame) {
        Some(code) => IrSignal::nec(code),
        None => IrSignal::from_raw(frame.to_vec()),
    }
}

/// True when both frames have the same shape and every duration matches within
/// `tolerance_percent` (or 120 µs, whichever is larger). Used to confirm repeated captures.
pub fn equivalent(a: &[u16], b: &[u16], tolerance_percent: u32) -> bool {
    if a.len() != b.len() || a.is_empty() {
        return false;
    }
    a.iter().zip(b).all(|(&x, &y)| {
        let reference = u32::from(x.max(y));
        let slack = 120u32.max(reference * tolerance_percent / 100);
        u32::from(x.abs_diff(y)) <= slack
    })
}

pub mod nec {
    use super::{Timings, near};

    pub const LEADER_MARK_US: u16 = 9000;
    pub const LEADER_SPACE_US: u16 = 4500;
    pub const REPEAT_SPACE_US: u16 = 2250;
    pub const BIT_MARK_US: u16 = 562;
    pub const ZERO_SPACE_US: u16 = 562;
    pub const ONE_SPACE_US: u16 = 1687;
    /// Leader + 32 bits + stop mark.
    pub const FRAME_LENGTH: usize = 2 + 32 * 2 + 1;

    pub fn encode(code: u32) -> Timings {
        let mut t = Vec::with_capacity(FRAME_LENGTH);
        t.push(LEADER_MARK_US);
        t.push(LEADER_SPACE_US);
        for byte in code.to_be_bytes() {
            for bit in 0..8 {
                // LSB first on the wire
                t.push(BIT_MARK_US);
                t.push(if (byte >> bit) & 1 != 0 { ONE_SPACE_US } else { ZERO_SPACE_US });
            }
        }
        t.push(BIT_MARK_US);
        t
    }

    pub fn decode(frame: &[u16]) -> Option<u32> {
        // Allow one trailing idle space. Anything longer is a different protocol that happens to
        // share NEC's leader (many AC remotes do) and must stay raw so no bits are lost.
        if frame.len() != FRAME_LENGTH && frame.len() != FRAME_LENGTH + 1 {
            return None;
        }
        if !near(frame[0], LEADER_MARK_US, 15) || !near(frame[1], LEADER_SPACE_US, 15) {
            return None;
        }
        const BIT_THRESHOLD_US: u16 = (ZERO_SPACE_US + ONE_SPACE_US) / 2;
        let mut code = 0u32;
        for i in 0..32 {
            let mark = frame[2 + 2 * i];
            let space = frame[3 + 2 * i];
            if !near(mark, BIT_MARK_US, 30) || space > ONE_SPACE_US + 600 {
                return None;
            }
            if space > BIT_THRESHOLD_US {
                let byte = i / 8;
                let bit = i % 8;
                code |= 1 << ((3 - byte) * 8 + bit);
            }
        }
        if !near(frame[FRAME_LENGTH - 1], BIT_MARK_US, 30) {
            return None;
        }
        Some(code)
    }

    /// The short "button still held" frame NEC remotes send after the first full frame.
    pub fn is_repeat(frame: &[u16]) -> bool {
        frame.len() >= 3
            && near(frame[0], LEADER_MARK_US, 15)
            && near(frame[1], REPEAT_SPACE_US, 20)
            && near(frame[2], BIT_MARK_US, 30)
    }
}
