//! The device model and its invariants.

use std::collections::{BTreeMap, BTreeSet};

use crate::accessory::{AccessoryType, ActionId, ActionKind, ActionSpec};
use crate::error::{ErrorCode, Result, fail};
use crate::ir_signal::{IrProtocol, IrSignal};

pub type DeviceId = String;
pub type CommandId = String;

pub const MAX_NAME_LENGTH: usize = 48;
pub const MAX_STEP_REPEAT: u8 = 30;
pub const MAX_STEP_WAIT_MS: u16 = 10_000;
pub const MAX_FRAME_REPEAT: u8 = 3;

/// An IR button scanned from the device's remote.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct IrCommand {
    pub id: CommandId,
    pub name: String,
    pub signal: IrSignal,
}

/// Press `command` `repeat` times, waiting `wait_ms` after each press.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Step {
    pub command: CommandId,
    pub repeat: u8,
    pub wait_ms: u16,
}

impl Step {
    pub fn new(command: impl Into<CommandId>, repeat: u8, wait_ms: u16) -> Self {
        Self { command: command.into(), repeat, wait_ms }
    }
}

/// What a trigger action sends. An empty sequence means "send nothing".
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Sequence {
    pub steps: Vec<Step>,
}

impl Sequence {
    pub fn new(steps: Vec<Step>) -> Self {
        Self { steps }
    }

    pub fn is_empty(&self) -> bool {
        self.steps.is_empty()
    }

    fn uses(&self, id: &str) -> bool {
        self.steps.iter().any(|s| s.command == id)
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Level {
    pub value: i32,
    /// Used in PerLevel mode only.
    pub sequence: Sequence,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum LevelMode {
    /// Each level has its own sequence (e.g. navigate a menu).
    #[default]
    PerLevel,
    /// Press `up` / `down` to move between adjacent levels.
    Stepped,
}

/// How a numeric HomeKit value (fan speed, temperature, brightness) becomes IR presses.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LevelBinding {
    pub mode: LevelMode,
    /// Sorted ascending by value, values unique.
    pub levels: Vec<Level>,

    // Stepped mode only.
    pub up: CommandId,
    pub down: CommandId,
    pub step_wait_ms: u16,
    /// Press `down` enough times to reach the lowest level before stepping up.
    /// Slower, but correct even if the physical remote changed the level.
    pub reset_first: bool,
}

impl Default for LevelBinding {
    fn default() -> Self {
        Self {
            mode: LevelMode::PerLevel,
            levels: Vec::new(),
            up: CommandId::new(),
            down: CommandId::new(),
            step_wait_ms: 250,
            reset_first: true,
        }
    }
}

impl LevelBinding {
    fn uses(&self, id: &str) -> bool {
        match self.mode {
            LevelMode::Stepped => self.up == id || self.down == id,
            LevelMode::PerLevel => self.levels.iter().any(|l| l.sequence.uses(id)),
        }
    }

    fn is_bound(&self) -> bool {
        if self.levels.is_empty() {
            return false;
        }
        match self.mode {
            LevelMode::Stepped => !self.up.is_empty() && !self.down.is_empty(),
            LevelMode::PerLevel => self.levels.iter().all(|l| !l.sequence.is_empty()),
        }
    }
}

/// What RedBridge believes the device is doing. IR has no feedback channel, so this is
/// only ever the result of what RedBridge itself last sent.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct AssumedState {
    pub on: bool,
    pub swing: bool,
    /// ModeCool / ModeHeat / ModeAuto
    pub mode: Option<ActionId>,
    /// Input1..Input4
    pub input: Option<ActionId>,
    /// Window coverings
    pub open: bool,
    pub levels: BTreeMap<ActionId, i32>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Device {
    pub id: DeviceId,
    pub name: String,
    pub room: String,
    pub kind: AccessoryType,
    pub commands: Vec<IrCommand>,
    pub triggers: BTreeMap<ActionId, Sequence>,
    pub levels: BTreeMap<ActionId, LevelBinding>,
    /// Skip sending when the assumed state already matches the request. Required when
    /// on and off share one toggle button, or a toggle would turn the device back off.
    pub skip_matching_state: bool,
    /// How many times each IR frame is sent per press, for devices that miss single frames.
    pub frame_repeat: u8,
    pub state: AssumedState,
}

impl Default for Device {
    fn default() -> Self {
        Self {
            id: DeviceId::new(),
            name: String::new(),
            room: String::new(),
            kind: AccessoryType::Switch,
            commands: Vec::new(),
            triggers: BTreeMap::new(),
            levels: BTreeMap::new(),
            skip_matching_state: true,
            frame_repeat: 1,
            state: AssumedState::default(),
        }
    }
}

impl Device {
    pub fn find_command(&self, id: &str) -> Option<&IrCommand> {
        self.commands.iter().find(|c| c.id == id)
    }

    pub fn find_command_mut(&mut self, id: &str) -> Option<&mut IrCommand> {
        self.commands.iter_mut().find(|c| c.id == id)
    }

    /// Labels of the actions that reference `command`, for "used by" hints and delete protection.
    pub fn actions_using(&self, command: &str) -> Vec<&'static str> {
        let triggers = self.triggers.iter().filter(|(_, seq)| seq.uses(command)).map(|(a, _)| a.label());
        let levels = self.levels.iter().filter(|(_, b)| b.uses(command)).map(|(a, _)| a.label());
        triggers.chain(levels).collect()
    }

    /// Number of the type's actions that will send something.
    pub fn bound_action_count(&self) -> usize {
        self.kind
            .actions()
            .iter()
            .filter(|spec| match spec.kind {
                ActionKind::Level => self.levels.get(&spec.id).is_some_and(LevelBinding::is_bound),
                ActionKind::Trigger => self.triggers.get(&spec.id).is_some_and(|s| !s.is_empty()),
            })
            .count()
    }

    /// The trigger is bound to a non-empty sequence.
    pub fn has_trigger(&self, action: ActionId) -> bool {
        self.triggers.get(&action).is_some_and(|s| !s.is_empty())
    }

    /// The level binding, if it has at least one level.
    pub fn level_binding(&self, action: ActionId) -> Option<&LevelBinding> {
        self.levels.get(&action).filter(|b| !b.levels.is_empty())
    }
}

fn validate_name(what: &str, name: &str) -> Result<()> {
    if name.is_empty() {
        return fail(ErrorCode::InvalidArgument, format!("{what} name is empty"));
    }
    if name.len() > MAX_NAME_LENGTH {
        return fail(ErrorCode::InvalidArgument, format!("{what} name is longer than {MAX_NAME_LENGTH} bytes"));
    }
    Ok(())
}

fn validate_sequence(d: &Device, place: &str, seq: &Sequence) -> Result<()> {
    for step in &seq.steps {
        if d.find_command(&step.command).is_none() {
            return fail(
                ErrorCode::InvalidArgument,
                format!("{place}: command '{}' does not exist on this device", step.command),
            );
        }
        if step.repeat == 0 || step.repeat > MAX_STEP_REPEAT {
            return fail(ErrorCode::InvalidArgument, format!("{place}: repeat must be 1-{MAX_STEP_REPEAT}"));
        }
        if step.wait_ms > MAX_STEP_WAIT_MS {
            return fail(ErrorCode::InvalidArgument, format!("{place}: wait must be at most {MAX_STEP_WAIT_MS} ms"));
        }
    }
    Ok(())
}

fn validate_levels(d: &Device, spec: &ActionSpec, b: &LevelBinding) -> Result<()> {
    let place = spec.key;
    for (i, level) in b.levels.iter().enumerate() {
        let v = level.value;
        if v < spec.level.min || v > spec.level.max {
            return fail(
                ErrorCode::InvalidArgument,
                format!("{place}: level {v} is outside {}-{}", spec.level.min, spec.level.max),
            );
        }
        if i > 0 && v <= b.levels[i - 1].value {
            return fail(ErrorCode::InvalidArgument, format!("{place}: levels must be ascending and unique"));
        }
    }
    if b.mode == LevelMode::Stepped {
        for cmd in [&b.up, &b.down] {
            if !cmd.is_empty() && d.find_command(cmd).is_none() {
                return fail(
                    ErrorCode::InvalidArgument,
                    format!("{place}: command '{cmd}' does not exist on this device"),
                );
            }
        }
        if b.step_wait_ms > MAX_STEP_WAIT_MS {
            return fail(ErrorCode::InvalidArgument, format!("{place}: wait must be at most {MAX_STEP_WAIT_MS} ms"));
        }
        return Ok(());
    }
    for level in &b.levels {
        validate_sequence(d, &format!("{place} {}", level.value), &level.sequence)?;
    }
    Ok(())
}

/// Checks every invariant the rest of the system relies on: references resolve,
/// actions belong to the type, and numbers are in range.
pub fn validate(d: &Device) -> Result<()> {
    if d.id.is_empty() {
        return fail(ErrorCode::InvalidArgument, "device id is empty");
    }
    validate_name("device", &d.name)?;
    if d.room.len() > MAX_NAME_LENGTH {
        return fail(ErrorCode::InvalidArgument, format!("room is longer than {MAX_NAME_LENGTH} bytes"));
    }
    if d.frame_repeat == 0 || d.frame_repeat > MAX_FRAME_REPEAT {
        return fail(ErrorCode::InvalidArgument, format!("frameRepeat must be 1-{MAX_FRAME_REPEAT}"));
    }

    let mut ids = BTreeSet::new();
    for c in &d.commands {
        if c.id.is_empty() || !ids.insert(c.id.as_str()) {
            return fail(ErrorCode::InvalidArgument, format!("command id '{}' is empty or duplicated", c.id));
        }
        validate_name("command", &c.name)?;
        if c.signal.protocol == IrProtocol::Raw && c.signal.raw.is_empty() {
            return fail(ErrorCode::InvalidArgument, format!("command '{}' has no timings", c.name));
        }
        if !(20_000..=60_000).contains(&c.signal.carrier_hz) {
            return fail(ErrorCode::InvalidArgument, format!("command '{}' carrier must be 20-60 kHz", c.name));
        }
    }

    for (&action, seq) in &d.triggers {
        let spec = d.kind.find_action(action).filter(|s| s.kind == ActionKind::Trigger);
        let Some(spec) = spec else {
            return fail(
                ErrorCode::InvalidArgument,
                format!("action '{}' is not a trigger of {}", action.key(), d.kind.key()),
            );
        };
        validate_sequence(d, spec.key, seq)?;
    }
    for (&action, binding) in &d.levels {
        let spec = d.kind.find_action(action).filter(|s| s.kind == ActionKind::Level);
        let Some(spec) = spec else {
            return fail(
                ErrorCode::InvalidArgument,
                format!("action '{}' is not a level of {}", action.key(), d.kind.key()),
            );
        };
        validate_levels(d, spec, binding)?;
    }
    Ok(())
}

/// Short, URL-safe identifier (8 chars of base32), e.g. "k3f9q2ma".
pub fn generate_id(random: &mut dyn FnMut() -> u32) -> String {
    const ALPHABET: &[u8; 32] = b"abcdefghijkmnpqrstuvwxyz23456789"; // no l/o/0/1
    let mut id = String::with_capacity(8);
    let mut bits = random();
    for i in 0..8 {
        if i == 6 {
            bits = random(); // 6 × 5 bits used; refill for the last two characters
        }
        id.push(char::from(ALPHABET[(bits & 31) as usize]));
        bits >>= 5;
    }
    id
}
