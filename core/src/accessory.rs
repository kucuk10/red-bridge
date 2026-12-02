//! Device types and the HomeKit actions each one offers.

/// How a device appears in the Home app. Each type maps to one HomeKit service.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Default)]
pub enum AccessoryType {
    /// Fan v2
    Fan,
    /// Heater Cooler
    AirConditioner,
    /// Television (+ Input Source, Television Speaker)
    Television,
    /// Lightbulb
    Light,
    /// Switch
    #[default]
    Switch,
    /// Window Covering
    WindowCovering,
}

impl AccessoryType {
    pub const ALL: [AccessoryType; 6] =
        [Self::Fan, Self::AirConditioner, Self::Television, Self::Light, Self::Switch, Self::WindowCovering];

    /// Stable identifier used in storage and the API.
    pub const fn key(self) -> &'static str {
        match self {
            Self::Fan => "fan",
            Self::AirConditioner => "airConditioner",
            Self::Television => "television",
            Self::Light => "light",
            Self::Switch => "switch",
            Self::WindowCovering => "windowCovering",
        }
    }

    pub fn from_key(key: &str) -> Option<Self> {
        Self::ALL.into_iter().find(|t| t.key() == key)
    }

    /// The actions this type offers, in the order the UI lists them.
    pub fn actions(self) -> &'static [ActionSpec] {
        match self {
            Self::Fan => &FAN,
            Self::AirConditioner => &AIR_CONDITIONER,
            Self::Television => &TELEVISION,
            Self::Light => &LIGHT,
            Self::Switch => &SWITCH,
            Self::WindowCovering => &WINDOW_COVERING,
        }
    }

    pub fn find_action(self, id: ActionId) -> Option<&'static ActionSpec> {
        self.actions().iter().find(|spec| spec.id == id)
    }
}

/// Everything a HomeKit controller can ask a device to do. Which ones apply depends on the type.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum ActionId {
    PowerOn,
    PowerOff,
    Speed,
    SwingOn,
    SwingOff,
    ModeCool,
    ModeHeat,
    ModeAuto,
    TargetTemperature,
    Input1,
    Input2,
    Input3,
    Input4,
    VolumeUp,
    VolumeDown,
    Mute,
    KeyUp,
    KeyDown,
    KeyLeft,
    KeyRight,
    KeySelect,
    KeyBack,
    KeyPlayPause,
    KeyInfo,
    Brightness,
    Open,
    Close,
    Stop,
}

impl ActionId {
    pub fn spec(self) -> &'static ActionSpec {
        &SPECS[self as usize]
    }

    /// Stable identifier used in storage and the API.
    pub fn key(self) -> &'static str {
        self.spec().key
    }

    pub fn label(self) -> &'static str {
        self.spec().label
    }

    pub fn kind(self) -> ActionKind {
        self.spec().kind
    }

    pub fn from_key(key: &str) -> Option<Self> {
        SPECS.iter().find(|spec| spec.key == key).map(|spec| spec.id)
    }

    /// Index of an input action (Input1 → 1), or 0 if this is not an input.
    pub const fn input_number(self) -> u32 {
        match self {
            Self::Input1 => 1,
            Self::Input2 => 2,
            Self::Input3 => 3,
            Self::Input4 => 4,
            _ => 0,
        }
    }

    pub const INPUTS: [ActionId; 4] = [Self::Input1, Self::Input2, Self::Input3, Self::Input4];
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ActionKind {
    /// Sends a sequence when HomeKit sets a discrete value.
    Trigger,
    /// Maps a numeric HomeKit value (speed, temperature) onto a set of levels.
    Level,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LevelSpec {
    pub unit: &'static str,
    pub min: i32,
    pub max: i32,
    /// Suggested levels for a new binding.
    pub defaults: &'static [i32],
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ActionSpec {
    pub id: ActionId,
    /// Stable identifier used in storage and the API.
    pub key: &'static str,
    /// Name shown in the UI.
    pub label: &'static str,
    pub kind: ActionKind,
    /// Only meaningful for `ActionKind::Level`.
    pub level: LevelSpec,
}

const NO_LEVEL: LevelSpec = LevelSpec { unit: "", min: 0, max: 0, defaults: &[] };
const PERCENT_QUARTERS: &[i32] = &[25, 50, 75, 100];
const PERCENT_FIFTHS: &[i32] = &[20, 40, 60, 80, 100];
const CELSIUS: &[i32] = &[16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30];

const fn trig(id: ActionId, key: &'static str, label: &'static str) -> ActionSpec {
    ActionSpec { id, key, label, kind: ActionKind::Trigger, level: NO_LEVEL }
}

const fn level(id: ActionId, key: &'static str, label: &'static str, level: LevelSpec) -> ActionSpec {
    ActionSpec { id, key, label, kind: ActionKind::Level, level }
}

use ActionId::*;

/// One entry per ActionId, in declaration order, so `ActionId::spec` can index directly.
static SPECS: [ActionSpec; 28] = [
    trig(PowerOn, "powerOn", "Turn on"),
    trig(PowerOff, "powerOff", "Turn off"),
    level(Speed, "speed", "Rotation speed", LevelSpec { unit: "%", min: 1, max: 100, defaults: PERCENT_QUARTERS }),
    trig(SwingOn, "swingOn", "Swing on"),
    trig(SwingOff, "swingOff", "Swing off"),
    trig(ModeCool, "modeCool", "Cool"),
    trig(ModeHeat, "modeHeat", "Heat"),
    trig(ModeAuto, "modeAuto", "Auto"),
    level(
        TargetTemperature,
        "targetTemperature",
        "Target temperature",
        LevelSpec { unit: "°C", min: 10, max: 35, defaults: CELSIUS },
    ),
    trig(Input1, "input1", "Input 1"),
    trig(Input2, "input2", "Input 2"),
    trig(Input3, "input3", "Input 3"),
    trig(Input4, "input4", "Input 4"),
    trig(VolumeUp, "volumeUp", "Volume up"),
    trig(VolumeDown, "volumeDown", "Volume down"),
    trig(Mute, "mute", "Mute"),
    trig(KeyUp, "keyUp", "Arrow up"),
    trig(KeyDown, "keyDown", "Arrow down"),
    trig(KeyLeft, "keyLeft", "Arrow left"),
    trig(KeyRight, "keyRight", "Arrow right"),
    trig(KeySelect, "keySelect", "Select"),
    trig(KeyBack, "keyBack", "Back"),
    trig(KeyPlayPause, "keyPlayPause", "Play / pause"),
    trig(KeyInfo, "keyInfo", "Info"),
    level(Brightness, "brightness", "Brightness", LevelSpec { unit: "%", min: 1, max: 100, defaults: PERCENT_FIFTHS }),
    trig(Open, "open", "Open"),
    trig(Close, "close", "Close"),
    trig(Stop, "stop", "Stop"),
];

const _: () = {
    let mut i = 0;
    while i < SPECS.len() {
        assert!(SPECS[i].id as usize == i, "SPECS must list every ActionId in declaration order");
        i += 1;
    }
    assert!(SPECS.len() == Stop as usize + 1);
};

const fn specs_for<const N: usize>(ids: [ActionId; N]) -> [ActionSpec; N] {
    let mut out = [SPECS[0]; N];
    let mut i = 0;
    while i < N {
        out[i] = SPECS[ids[i] as usize];
        i += 1;
    }
    out
}

static FAN: [ActionSpec; 5] = specs_for([PowerOn, PowerOff, Speed, SwingOn, SwingOff]);
static AIR_CONDITIONER: [ActionSpec; 8] =
    specs_for([PowerOn, PowerOff, ModeCool, ModeHeat, ModeAuto, TargetTemperature, SwingOn, SwingOff]);
static TELEVISION: [ActionSpec; 17] = specs_for([
    PowerOn,
    PowerOff,
    Input1,
    Input2,
    Input3,
    Input4,
    VolumeUp,
    VolumeDown,
    Mute,
    KeyUp,
    KeyDown,
    KeyLeft,
    KeyRight,
    KeySelect,
    KeyBack,
    KeyPlayPause,
    KeyInfo,
]);
static LIGHT: [ActionSpec; 3] = specs_for([PowerOn, PowerOff, Brightness]);
static SWITCH: [ActionSpec; 2] = specs_for([PowerOn, PowerOff]);
static WINDOW_COVERING: [ActionSpec; 3] = specs_for([Open, Close, Stop]);

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_key_round_trips() {
        for t in AccessoryType::ALL {
            assert_eq!(AccessoryType::from_key(t.key()), Some(t));
            for spec in t.actions() {
                assert_eq!(ActionId::from_key(spec.key), Some(spec.id));
                assert!(t.find_action(spec.id).is_some());
            }
        }
        assert_eq!(ActionId::from_key("nope"), None);
        assert!(AccessoryType::Switch.find_action(ActionId::Speed).is_none());
    }
}
