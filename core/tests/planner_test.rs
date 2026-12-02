mod common;

use common::*;
use redbridge_core::planner::plan;
use redbridge_core::*;

fn names(p: &Plan) -> Vec<&str> {
    p.presses.iter().map(|x| x.command_name.as_str()).collect()
}

fn count(p: &Plan, name: &str) -> usize {
    p.presses.iter().filter(|x| x.command_name == name).count()
}

#[test]
fn toggle_power_is_only_sent_when_the_assumed_state_differs() {
    let mut d = menu_fan();
    d.state.on = false;

    let on = plan(&d, &Request::SetPower { on: true }).unwrap();
    assert_eq!(names(&on), ["Power"]);
    assert!(on.next.on);
    assert!(!on.skipped);

    d.state = on.next;
    let again = plan(&d, &Request::SetPower { on: true }).unwrap();
    assert!(again.presses.is_empty());
    assert!(again.skipped);

    // Unless skipping is turned off.
    d.skip_matching_state = false;
    let forced = plan(&d, &Request::SetPower { on: true }).unwrap();
    assert_eq!(forced.presses.len(), 1);
}

#[test]
fn per_level_binding_snaps_to_the_nearest_level_and_sends_its_sequence() {
    let mut d = menu_fan();

    let p = plan(&d, &Request::SetLevel { action: ActionId::Speed, value: 70 }).unwrap();
    assert_eq!(p.applied_level, Some(75));
    assert_eq!(p.next.levels[&ActionId::Speed], 75);
    // Menu, Down×2, OK, Speed-×4, Speed+×2, OK
    assert_eq!(p.presses.len(), 1 + 2 + 1 + 4 + 2 + 1);
    assert_eq!(p.presses[0].command_name, "Menu");
    assert_eq!(p.presses[0].wait_ms, 500);
    assert_eq!(count(&p, "Speed +"), 2);
    assert_eq!(p.presses.last().unwrap().command_name, "OK");

    // Ties round up: 38 is nearer 50, 37 nearer 25.
    let tie = plan(&d, &Request::SetLevel { action: ActionId::Speed, value: 38 }).unwrap();
    assert_eq!(tie.applied_level, Some(50));
    let exact = plan(&d, &Request::SetLevel { action: ActionId::Speed, value: 37 }).unwrap();
    assert_eq!(exact.applied_level, Some(25));

    // Same level is skipped.
    d.state.levels.insert(ActionId::Speed, 75);
    let same = plan(&d, &Request::SetLevel { action: ActionId::Speed, value: 80 }).unwrap();
    assert!(same.skipped);
    assert!(same.presses.is_empty());
}

#[test]
fn stepped_binding_moves_by_the_difference_from_the_assumed_level() {
    let mut d = stepped_ac(false);
    d.state.levels.insert(ActionId::TargetTemperature, 22);

    let up = plan(&d, &Request::SetLevel { action: ActionId::TargetTemperature, value: 25 }).unwrap();
    assert_eq!(names(&up), ["Temp +"; 3]);
    assert_eq!(up.presses[0].wait_ms, 300);

    let down = plan(&d, &Request::SetLevel { action: ActionId::TargetTemperature, value: 18 }).unwrap();
    assert_eq!(names(&down), ["Temp -"; 4]);

    // Unknown starting level falls back to a reset.
    d.state.levels.clear();
    let p = plan(&d, &Request::SetLevel { action: ActionId::TargetTemperature, value: 18 }).unwrap();
    assert_eq!(count(&p, "Temp -"), 14);
    assert_eq!(count(&p, "Temp +"), 2);
}

#[test]
fn stepped_binding_with_reset_first_always_starts_from_the_lowest_level() {
    let mut d = stepped_ac(true);
    d.state.levels.insert(ActionId::TargetTemperature, 22);
    let p = plan(&d, &Request::SetLevel { action: ActionId::TargetTemperature, value: 23 }).unwrap();
    assert_eq!(count(&p, "Temp -"), 14);
    assert_eq!(count(&p, "Temp +"), 7);
    // All downs come before any up.
    let first_up = p.presses.iter().position(|x| x.command_name == "Temp +").unwrap();
    assert!(p.presses[first_up..].iter().all(|x| x.command_name == "Temp +"));
}

#[test]
fn exclusive_triggers_track_mode_and_skip_repeats() {
    let mut d = stepped_ac(true);
    d.triggers.insert(ActionId::ModeCool, seq(&[("power", 1, 0)]));

    let cool = plan(&d, &Request::Trigger(ActionId::ModeCool)).unwrap();
    assert_eq!(cool.next.mode, Some(ActionId::ModeCool));
    assert_eq!(cool.presses.len(), 1);

    d.state = cool.next;
    assert!(plan(&d, &Request::Trigger(ActionId::ModeCool)).unwrap().skipped);

    // Unbound action: success, nothing sent, state still tracked.
    let heat = plan(&d, &Request::Trigger(ActionId::ModeHeat)).unwrap();
    assert!(heat.presses.is_empty());
    assert_eq!(heat.next.mode, Some(ActionId::ModeHeat));
}

#[test]
fn window_covering_open_close_maps_to_power() {
    let mut d = Device {
        id: "blinds01".into(),
        name: "Blinds".into(),
        kind: AccessoryType::WindowCovering,
        commands: vec![nec_command("up", "Up", 1), nec_command("dn", "Down", 2)],
        ..Device::default()
    };
    d.triggers.insert(ActionId::Open, seq(&[("up", 1, 0)]));
    d.triggers.insert(ActionId::Close, seq(&[("dn", 1, 0)]));

    let open = plan(&d, &Request::SetPower { on: true }).unwrap();
    assert_eq!(names(&open), ["Up"]);
    assert!(open.next.open);
}

#[test]
fn requests_for_actions_the_type_does_not_have_are_rejected() {
    let d = menu_fan();
    assert!(plan(&d, &Request::Trigger(ActionId::ModeCool)).is_err());
    assert!(plan(&d, &Request::SetLevel { action: ActionId::Brightness, value: 50 }).is_err());
    assert!(plan(&d, &Request::Trigger(ActionId::Speed)).is_err());
}
