//! Turns a HomeKit-style request into IR presses, given a device's bindings and assumed state.

use crate::accessory::{AccessoryType, ActionId, ActionKind};
use crate::device::{AssumedState, Device, Level, LevelMode, Sequence};
use crate::error::{ErrorCode, Result, fail};
use crate::ir_signal::IrSignal;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Request {
    /// Turn the device on or off (PowerOn / PowerOff, or Open / Close for window coverings).
    SetPower { on: bool },
    /// Fire a trigger action (mode, input, swing, remote key, ...).
    Trigger(ActionId),
    /// Set a level action to a value in the action's unit. The value snaps to the nearest level.
    SetLevel { action: ActionId, value: i32 },
}

impl Request {
    /// Short description for logs, e.g. "on", "Cool", "Rotation speed 75".
    pub fn describe(&self) -> String {
        match *self {
            Self::SetPower { on } => if on { "on" } else { "off" }.to_owned(),
            Self::Trigger(action) => action.label().to_owned(),
            Self::SetLevel { action, value } => format!("{} {value}", action.label()),
        }
    }
}

/// One IR button press: send the signal, then wait.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Press {
    pub signal: IrSignal,
    pub wait_ms: u16,
    /// For logs.
    pub command_name: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Plan {
    pub presses: Vec<Press>,
    /// State after the presses have been sent. Commit it once they are queued.
    pub next: AssumedState,
    /// For level requests, the value the request snapped to. HomeKit should show this.
    pub applied_level: Option<i32>,
    /// True when the request was skipped because the state already matched.
    pub skipped: bool,
}

impl Plan {
    fn new(next: AssumedState) -> Self {
        Self { next, ..Self::default() }
    }

    fn skipped(next: AssumedState) -> Self {
        Self { next, skipped: true, ..Self::default() }
    }
}

fn is_mode(a: ActionId) -> bool {
    matches!(a, ActionId::ModeCool | ActionId::ModeHeat | ActionId::ModeAuto)
}

fn append_presses(d: &Device, id: &str, count: usize, wait_ms: u16, out: &mut Vec<Press>) -> Result<()> {
    let Some(cmd) = d.find_command(id) else {
        return fail(ErrorCode::NotFound, format!("command '{id}' does not exist"));
    };
    out.extend(
        std::iter::repeat_with(|| Press { signal: cmd.signal.clone(), wait_ms, command_name: cmd.name.clone() })
            .take(count),
    );
    Ok(())
}

/// Index of the level closest to `value`; ties go to the higher level.
fn nearest_level(levels: &[Level], value: i32) -> usize {
    let mut best = 0;
    for i in 1..levels.len() {
        if (levels[i].value - value).abs() <= (levels[best].value - value).abs() {
            best = i;
        }
    }
    best
}

fn send_trigger(d: &Device, action: ActionId, next: AssumedState) -> Result<Plan> {
    let mut p = Plan::new(next);
    if let Some(seq) = d.triggers.get(&action) {
        p.presses = expand(d, seq)?;
    }
    // Not bound: HomeKit still gets a success, nothing is sent.
    Ok(p)
}

fn plan_power(d: &Device, on: bool) -> Result<Plan> {
    let covering = d.kind == AccessoryType::WindowCovering;
    let current = if covering { d.state.open } else { d.state.on };
    let mut next = d.state.clone();
    if covering {
        next.open = on;
    } else {
        next.on = on;
    }
    if d.skip_matching_state && current == on {
        return Ok(Plan::skipped(next));
    }
    let action = match (covering, on) {
        (true, true) => ActionId::Open,
        (true, false) => ActionId::Close,
        (false, true) => ActionId::PowerOn,
        (false, false) => ActionId::PowerOff,
    };
    send_trigger(d, action, next)
}

fn plan_trigger(d: &Device, action: ActionId) -> Result<Plan> {
    if d.kind.find_action(action).is_none_or(|s| s.kind != ActionKind::Trigger) {
        return fail(
            ErrorCode::InvalidArgument,
            format!("'{}' is not a trigger action of {}", action.key(), d.kind.key()),
        );
    }

    match action {
        ActionId::PowerOn | ActionId::PowerOff => return plan_power(d, action == ActionId::PowerOn),
        ActionId::Open | ActionId::Close => return plan_power(d, action == ActionId::Open),
        _ => {}
    }

    let mut next = d.state.clone();
    let mut matches = false;
    if matches!(action, ActionId::SwingOn | ActionId::SwingOff) {
        next.swing = action == ActionId::SwingOn;
        matches = d.state.swing == next.swing;
    } else if is_mode(action) {
        next.mode = Some(action);
        matches = d.state.mode == Some(action);
    } else if action.input_number() != 0 {
        next.input = Some(action);
        matches = d.state.input == Some(action);
    }
    // Remote keys, volume and Stop carry no state: always send.

    if d.skip_matching_state && matches {
        return Ok(Plan::skipped(next));
    }
    send_trigger(d, action, next)
}

fn plan_level(d: &Device, action: ActionId, value: i32) -> Result<Plan> {
    let Some(spec) = d.kind.find_action(action).filter(|s| s.kind == ActionKind::Level) else {
        return fail(
            ErrorCode::InvalidArgument,
            format!("'{}' is not a level action of {}", action.key(), d.kind.key()),
        );
    };
    let Some(b) = d.level_binding(action) else {
        return Ok(Plan::new(d.state.clone())); // Not bound.
    };

    let target = nearest_level(&b.levels, value);
    let target_value = b.levels[target].value;
    let current_index =
        d.state.levels.get(&action).and_then(|current| b.levels.iter().position(|l| l.value == *current));

    let mut p = Plan::new(d.state.clone());
    p.applied_level = Some(target_value);
    p.next.levels.insert(action, target_value);

    if d.skip_matching_state && current_index == Some(target) {
        p.skipped = true;
        return Ok(p);
    }

    if b.mode == LevelMode::PerLevel {
        p.presses = expand(d, &b.levels[target].sequence)?;
        return Ok(p);
    }

    if b.up.is_empty() || b.down.is_empty() {
        return fail(ErrorCode::InvalidArgument, format!("{}: up and down commands are not set", spec.key));
    }
    let wait = b.step_wait_ms;
    match current_index.filter(|_| !b.reset_first) {
        Some(current) if target > current => append_presses(d, &b.up, target - current, wait, &mut p.presses)?,
        Some(current) => append_presses(d, &b.down, current - target, wait, &mut p.presses)?,
        // Reset requested, or no known starting point (stepping would be guesswork).
        None => {
            append_presses(d, &b.down, b.levels.len() - 1, wait, &mut p.presses)?;
            append_presses(d, &b.up, target, wait, &mut p.presses)?;
        }
    }
    Ok(p)
}

/// Expands a sequence into presses. Exposed so the UI's "Test" button sends exactly what HomeKit would.
pub fn expand(device: &Device, sequence: &Sequence) -> Result<Vec<Press>> {
    let mut out = Vec::new();
    for step in &sequence.steps {
        append_presses(device, &step.command, usize::from(step.repeat), step.wait_ms, &mut out)?;
    }
    Ok(out)
}

/// Works out which IR presses fulfil `request`, given the device's bindings and assumed state.
/// Pure: has no side effects and does not modify the device.
pub fn plan(device: &Device, request: &Request) -> Result<Plan> {
    match *request {
        Request::SetPower { on } => plan_power(device, on),
        Request::Trigger(action) => plan_trigger(device, action),
        Request::SetLevel { action, value } => plan_level(device, action, value),
    }
}
