use redbridge_core::ir_signal::{classify, equivalent, nec};
use redbridge_core::*;

#[test]
fn nec_encodes_leader_lsb_first_bits_and_stop_mark() {
    let t = nec::encode(0x807F02FD);
    assert_eq!(t.len(), nec::FRAME_LENGTH);
    assert_eq!(t[0], nec::LEADER_MARK_US);
    assert_eq!(t[1], nec::LEADER_SPACE_US);
    // First byte 0x80 is sent LSB first: seven zeros, then a one.
    for bit in 0..7 {
        assert_eq!(t[3 + 2 * bit], nec::ZERO_SPACE_US);
    }
    assert_eq!(t[3 + 2 * 7], nec::ONE_SPACE_US);
    assert_eq!(*t.last().unwrap(), nec::BIT_MARK_US);
}

#[test]
fn nec_round_trips() {
    for code in [0x00FF00FF, 0x807F02FD, 0x20DF10EF, 0xFFFFFFFF, 0x00000000] {
        assert_eq!(nec::decode(&nec::encode(code)), Some(code), "{code:#x}");
    }
}

#[test]
fn nec_decode_tolerates_receiver_distortion() {
    // TSOP-style receivers stretch marks and shorten spaces by ~100-150 µs.
    let mut t = nec::encode(0x20DF10EF);
    for (i, v) in t.iter_mut().enumerate() {
        *v = if i % 2 == 0 { *v + 140 } else { *v - 140 };
    }
    assert_eq!(nec::decode(&t), Some(0x20DF10EF));
    // With a trailing idle space.
    t.push(30000);
    assert_eq!(nec::decode(&t), Some(0x20DF10EF));
}

#[test]
fn nec_decode_rejects_other_shapes() {
    assert_eq!(nec::decode(&[9000, 4500, 560]), None);

    let mut wrong_leader = nec::encode(0x12345678);
    wrong_leader[0] = 3400;
    wrong_leader[1] = 1700;
    assert_eq!(nec::decode(&wrong_leader), None);

    // A longer frame with an NEC-like leader stays raw.
    let mut longer = nec::encode(0x12345678);
    let at = longer.len() - 1;
    longer.splice(at..at, [562, 562, 562, 1687]);
    assert_eq!(nec::decode(&longer), None);
}

#[test]
fn nec_repeat_frame_is_recognised() {
    assert!(nec::is_repeat(&[9000, 2250, 562]));
    assert!(!nec::is_repeat(&nec::encode(0x807F02FD)));
}

#[test]
fn classify_keeps_unknown_protocols_raw_and_decodes_nec() {
    let n = classify(&nec::encode(0x807F02FD));
    assert_eq!(n.protocol, IrProtocol::Nec);
    assert_eq!(n.code, 0x807F02FD);
    assert_eq!(n.timings(), nec::encode(0x807F02FD));

    let raw = vec![3400, 1700, 430, 1290, 430, 430, 430];
    let r = classify(&raw);
    assert_eq!(r.protocol, IrProtocol::Raw);
    assert_eq!(r.timings(), raw);
}

#[test]
fn equivalent_compares_frames_within_tolerance() {
    let a = [3400, 1700, 430, 1290, 430];
    assert!(equivalent(&a, &[3500, 1650, 520, 1250, 400], 25));
    assert!(!equivalent(&a, &[3400, 1700, 430, 430, 430], 25));
    assert!(!equivalent(&a, &[3400, 1700, 430], 25));
    assert!(!equivalent(&[], &[], 25));
}
