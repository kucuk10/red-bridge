mod common;

use common::*;
use redbridge_core::json;
use redbridge_core::*;

#[test]
fn device_round_trips_through_json_text() {
    for mut d in [menu_fan(), stepped_ac(true)] {
        d.state.on = true;
        d.state.mode = Some(ActionId::ModeCool);
        d.state.levels.insert(ActionId::Speed, 50);
        let text = json::print(&json::device_to_json(&d));
        let parsed = json::parse(text.as_bytes()).unwrap();
        let back = json::device_from_json(&parsed).unwrap_or_else(|e| panic!("{}: {e}", d.name));
        assert_eq!(back, d);
    }
}

#[test]
fn device_fields_keep_their_documented_order() {
    let text = json::print(&json::device_to_json(&menu_fan()));
    assert!(text.starts_with(r#"{"id":"fan00001","name":"Living Room Fan","room":"Living Room","type":"fan","skipMatchingState":true,"frameRepeat":1,"commands":["#), "{text}");
}

#[test]
fn nec_codes_are_stored_as_hex_strings() {
    let text = json::print(&json::signal_to_json(&IrSignal::nec(0x807F02FD)));
    assert!(text.contains(r#""0x807F02FD""#), "{text}");
    assert!(!text.contains("timings"));
}

#[test]
fn malformed_input_is_reported_not_crashed_on() {
    let check = |text: &str, expect: &str| {
        let root = json::parse(text.as_bytes()).unwrap();
        let err = json::device_from_json(&root).unwrap_err();
        assert!(err.message.contains(expect), "{text}: {err}");
    };
    check(r#"{"name":"x","type":"fan"}"#, "id");
    check(r#"{"id":"a","name":"x","type":"toaster"}"#, "toaster");
    check(r#"{"id":"a","name":"x","type":"fan","frameRepeat":1.5}"#, "frameRepeat");
    check(
        r#"{"id":"a","name":"x","type":"fan","commands":[{"id":"c","name":"P","signal":{"protocol":"nec","code":"zz"}}]}"#,
        "hex",
    );
    check(r#"{"id":"a","name":"x","type":"fan","actions":{"powerOn":{"steps":[{"command":"nope"}]}}}"#, "nope");
    check(r#"{"id":"a","name":"x","type":"fan","actions":{"warp":{"steps":[]}}}"#, "warp");
    check(
        r#"{"id":"a","name":"x","type":"fan","commands":[{"id":"c","name":"P","signal":{"protocol":"raw","timings":[70000]}}]}"#,
        "range",
    );

    assert!(json::parse(b"{not json").is_err());
}

#[test]
fn actions_from_json_leaves_the_device_untouched_on_error() {
    let mut d = menu_fan();
    let before = d.clone();
    let root = json::parse(br#"{"powerOn":{"steps":[]},"speed":{"mode":"sideways"}}"#).unwrap();
    assert!(json::actions_from_json(&root, &mut d).is_err());
    assert_eq!(d, before);
}

#[test]
fn null_unbinds_an_action() {
    let mut d = menu_fan();
    let root = json::parse(br#"{"powerOn":{"steps":[{"command":"power"}]},"swingOn":null}"#).unwrap();
    json::actions_from_json(&root, &mut d).unwrap();
    assert_eq!(d.triggers.len(), 1);
    assert!(d.levels.is_empty());
    assert_eq!(d.triggers[&ActionId::PowerOn].steps[0].repeat, 1);
}
