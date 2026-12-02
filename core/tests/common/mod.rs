#![allow(dead_code)]

use redbridge_core::*;

pub fn nec_command(id: &str, name: &str, code: u32) -> IrCommand {
    IrCommand { id: id.into(), name: name.into(), signal: IrSignal::nec(code) }
}

pub fn seq(steps: &[(&str, u8, u16)]) -> Sequence {
    Sequence::new(steps.iter().map(|&(c, r, w)| Step::new(c, r, w)).collect())
}

/// A fan whose speed is set through a menu.
pub fn menu_fan() -> Device {
    let mut d = Device {
        id: "fan00001".into(),
        name: "Living Room Fan".into(),
        room: "Living Room".into(),
        kind: AccessoryType::Fan,
        commands: vec![
            nec_command("power", "Power", 0x807F02FD),
            nec_command("spup", "Speed +", 0x807F12ED),
            nec_command("spdn", "Speed -", 0x807F32CD),
            nec_command("swing", "Swing", 0x807F0AF5),
            nec_command("menu", "Menu", 0x807F22DD),
            nec_command("down", "Down", 0x807F58A7),
            nec_command("ok", "OK", 0x807FA857),
        ],
        ..Device::default()
    };
    d.triggers.insert(ActionId::PowerOn, seq(&[("power", 1, 0)]));
    d.triggers.insert(ActionId::PowerOff, seq(&[("power", 1, 0)]));
    d.triggers.insert(ActionId::SwingOn, seq(&[("swing", 1, 0)]));
    d.triggers.insert(ActionId::SwingOff, seq(&[("swing", 1, 0)]));

    let mut speed = LevelBinding { mode: LevelMode::PerLevel, ..LevelBinding::default() };
    for n in 1..=4u8 {
        let mut s = seq(&[("menu", 1, 500), ("down", 2, 250), ("ok", 1, 400), ("spdn", 4, 200)]);
        if n > 1 {
            s.steps.push(Step::new("spup", n - 1, 200));
        }
        s.steps.push(Step::new("ok", 1, 0));
        speed.levels.push(Level { value: i32::from(n) * 25, sequence: s });
    }
    d.levels.insert(ActionId::Speed, speed);
    d
}

/// An AC with Temp +/- buttons, set up for stepped levels 16-30 °C.
pub fn stepped_ac(reset_first: bool) -> Device {
    let mut d = Device {
        id: "ac000001".into(),
        name: "Bedroom AC".into(),
        kind: AccessoryType::AirConditioner,
        commands: vec![
            IrCommand {
                id: "power".into(),
                name: "Power".into(),
                signal: IrSignal::from_raw(vec![3400, 1700, 430, 1290, 430]),
            },
            nec_command("tup", "Temp +", 0x10EF20DF),
            nec_command("tdn", "Temp -", 0x10EFA05F),
        ],
        ..Device::default()
    };
    let temp = LevelBinding {
        mode: LevelMode::Stepped,
        levels: (16..=30).map(|value| Level { value, sequence: Sequence::default() }).collect(),
        up: "tup".into(),
        down: "tdn".into(),
        step_wait_ms: 300,
        reset_first,
    };
    d.levels.insert(ActionId::TargetTemperature, temp);
    d
}
