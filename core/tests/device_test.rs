mod common;

use std::collections::BTreeSet;

use common::*;
use redbridge_core::device::{generate_id, validate};
use redbridge_core::*;

#[test]
fn fixtures_are_valid() {
    assert!(validate(&menu_fan()).is_ok());
    assert!(validate(&stepped_ac(true)).is_ok());
}

#[test]
fn validate_rejects_unknown_command_in_a_step() {
    let mut d = menu_fan();
    d.triggers.get_mut(&ActionId::PowerOn).unwrap().steps[0].command = "missing".into();
    let err = validate(&d).unwrap_err();
    assert!(err.message.contains("missing"), "{err}");
}

#[test]
fn validate_rejects_action_from_another_type() {
    let mut d = menu_fan();
    d.triggers.insert(ActionId::ModeCool, seq(&[("power", 1, 0)]));
    assert!(validate(&d).is_err());
}

#[test]
fn validate_rejects_zero_repeat() {
    let mut d = menu_fan();
    d.triggers.get_mut(&ActionId::PowerOn).unwrap().steps[0].repeat = 0;
    assert!(validate(&d).is_err());
}

#[test]
fn validate_rejects_levels_out_of_order() {
    let mut d = menu_fan();
    d.levels.get_mut(&ActionId::Speed).unwrap().levels.swap(0, 1);
    assert!(validate(&d).is_err());
}

#[test]
fn validate_rejects_duplicate_command_id() {
    let mut d = menu_fan();
    let first = d.commands[0].clone();
    d.commands.push(first);
    assert!(validate(&d).is_err());
}

#[test]
fn validate_rejects_frame_repeat_out_of_range() {
    let mut d = menu_fan();
    d.frame_repeat = 0;
    assert!(validate(&d).is_err());
}

#[test]
fn actions_using_and_bound_action_count() {
    let d = menu_fan();
    assert_eq!(d.actions_using("power").len(), 2);
    assert_eq!(d.actions_using("ok"), vec!["Rotation speed"]);
    assert!(d.actions_using("nothing").is_empty());
    assert_eq!(d.bound_action_count(), AccessoryType::Fan.actions().len());

    let mut bare = d.clone();
    bare.triggers.remove(&ActionId::SwingOff);
    assert_eq!(bare.bound_action_count(), d.bound_action_count() - 1);
}

#[test]
fn generate_id_is_8_url_safe_characters() {
    let mut state = 12345u32;
    let mut rng = || {
        state = state.wrapping_mul(1664525).wrapping_add(1013904223);
        state
    };
    let mut seen = BTreeSet::new();
    for _ in 0..1000 {
        let id = generate_id(&mut rng);
        assert_eq!(id.len(), 8);
        assert!(id.chars().all(|c| "abcdefghijkmnpqrstuvwxyz23456789".contains(c)), "{id}");
        seen.insert(id);
    }
    assert_eq!(seen.len(), 1000);
}
