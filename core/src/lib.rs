//! Platform-independent RedBridge logic: the device model, validation, the NEC codec,
//! the action planner (HomeKit request + assumed state → IR presses) and the JSON format.
//!
//! Nothing in here touches ESP-IDF, so it builds and is unit-tested on the development
//! machine with `cargo test`.

pub mod accessory;
pub mod device;
pub mod error;
pub mod ir_signal;
pub mod json;
pub mod planner;

pub use accessory::{AccessoryType, ActionId, ActionKind, ActionSpec, LevelSpec};
pub use device::{
    AssumedState, CommandId, Device, DeviceId, IrCommand, Level, LevelBinding, LevelMode, Sequence, Step,
};
pub use error::{Error, ErrorCode, Result, fail};
pub use ir_signal::{IrProtocol, IrSignal, Timings};
pub use planner::{Plan, Press, Request};
