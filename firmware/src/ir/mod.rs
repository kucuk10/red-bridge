//! RMT drivers: the IR emitter (38 kHz carrier), the receiver, and the button learner.

mod learner;
mod receiver;
mod transmitter;

pub use learner::IrLearner;
pub use receiver::{IrReceiver, ReceiverConfig};
pub use transmitter::IrTransmitter;

/// RMT tick resolution for both directions: 1 tick = 1 µs.
const RESOLUTION_HZ: u32 = 1_000_000;
