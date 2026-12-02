use std::ptr;
use std::time::Duration;

use esp_idf_svc::sys::{self, rmt_channel_handle_t, rmt_encoder_handle_t};
use log::info;
use redbridge_core::ir_signal::DEFAULT_CARRIER_HZ;
use redbridge_core::{ErrorCode, IrSignal, Result, fail};

use super::RESOLUTION_HZ;
use crate::esp::check;

/// RMT memory in symbols. On the original ESP32 each block is 64 symbols and transmit
/// refills it on the fly, so 2 blocks are plenty even for long AC frames.
const MEM_BLOCK_SYMBOLS: usize = 128;
const DUTY_CYCLE: f32 = 0.33;
/// 15-bit duration field of an RMT symbol half.
const MAX_TICKS: u32 = 0x7FFF;
const SEND_TIMEOUT_MS: i32 = 1000;

/// Sends IR frames on an LED through the RMT peripheral, modulated onto a carrier.
/// Owned by a single task (see `IrExecutor`).
pub struct IrTransmitter {
    channel: rmt_channel_handle_t,
    encoder: rmt_encoder_handle_t,
    carrier_hz: u32,
    /// RMT symbols, each one `rmt_symbol_word_t`: duration0 in bits 0-14, level0 in bit 15,
    /// duration1 in bits 16-30, level1 in bit 31.
    symbols: Vec<u32>,
}

// The RMT handles are owned exclusively by this value and only used through `&mut self`.
unsafe impl Send for IrTransmitter {}

impl IrTransmitter {
    pub fn new(gpio: i32) -> Result<Self> {
        let config = sys::rmt_tx_channel_config_t {
            gpio_num: gpio,
            clk_src: sys::soc_periph_rmt_clk_src_t_RMT_CLK_SRC_DEFAULT,
            resolution_hz: RESOLUTION_HZ,
            mem_block_symbols: MEM_BLOCK_SYMBOLS,
            trans_queue_depth: 4,
            ..Default::default()
        };
        let mut channel = ptr::null_mut();
        check(unsafe { sys::rmt_new_tx_channel(&config, &mut channel) }, "rmt_new_tx_channel")?;

        let encoder_config = sys::rmt_copy_encoder_config_t::default();
        let mut encoder = ptr::null_mut();
        if let Err(e) =
            check(unsafe { sys::rmt_new_copy_encoder(&encoder_config, &mut encoder) }, "rmt_new_copy_encoder")
        {
            unsafe { sys::rmt_del_channel(channel) };
            return Err(e);
        }

        // From here on Drop cleans up.
        let mut tx = Self { channel, encoder, carrier_hz: 0, symbols: Vec::new() };
        tx.apply_carrier(DEFAULT_CARRIER_HZ)?;
        check(unsafe { sys::rmt_enable(channel) }, "rmt_enable")?;
        info!("IR emitter on GPIO {gpio}");
        Ok(tx)
    }

    fn apply_carrier(&mut self, hz: u32) -> Result<()> {
        if hz == self.carrier_hz {
            return Ok(());
        }
        let carrier = sys::rmt_carrier_config_t { frequency_hz: hz, duty_cycle: DUTY_CYCLE, ..Default::default() };
        check(unsafe { sys::rmt_apply_carrier(self.channel, &carrier) }, "rmt_apply_carrier")?;
        self.carrier_hz = hz;
        Ok(())
    }

    /// Sends `signal` `frames` times, `frame_gap` apart, and blocks until the last frame is out.
    pub fn send(&mut self, signal: &IrSignal, frames: u8, frame_gap: Duration) -> Result<()> {
        self.apply_carrier(signal.carrier_hz)?;
        encode_symbols(&signal.timings(), &mut self.symbols);
        if self.symbols.is_empty() {
            return fail(ErrorCode::InvalidArgument, "signal has no timings");
        }

        let config = sys::rmt_transmit_config_t { loop_count: 0, ..Default::default() };
        for i in 0..frames {
            if i > 0 {
                std::thread::sleep(frame_gap);
            }
            let bytes = self.symbols.len() * size_of::<u32>();
            check(
                unsafe { sys::rmt_transmit(self.channel, self.encoder, self.symbols.as_ptr().cast(), bytes, &config) },
                "rmt_transmit",
            )?;
            // Wait per frame: `symbols` must stay untouched until the encoder has copied it out.
            check(unsafe { sys::rmt_tx_wait_all_done(self.channel, SEND_TIMEOUT_MS) }, "rmt_tx_wait_all_done")?;
        }
        Ok(())
    }
}

impl Drop for IrTransmitter {
    fn drop(&mut self) {
        unsafe {
            sys::rmt_disable(self.channel);
            sys::rmt_del_encoder(self.encoder);
            sys::rmt_del_channel(self.channel);
        }
    }
}

/// Packs alternating mark/space durations into RMT symbols, splitting anything longer than
/// the 15-bit field. A zero duration would end the transmission early, so an odd tail is
/// padded with a short space.
fn encode_symbols(timings: &[u16], out: &mut Vec<u32>) {
    out.clear();
    // Each half is (level << 15) | ticks; two halves make one symbol.
    let mut halves = Vec::with_capacity(timings.len() + 1);
    for (i, &duration) in timings.iter().enumerate() {
        let level = if i % 2 == 0 { 1 } else { 0 }; // marks carry the carrier
        let mut remaining = u32::from(duration);
        while remaining > 0 {
            let chunk = remaining.min(MAX_TICKS);
            halves.push((level << 15) | chunk);
            remaining -= chunk;
        }
    }
    if halves.len() % 2 == 1 {
        halves.push(100);
    }
    out.extend(halves.chunks_exact(2).map(|pair| pair[0] | (pair[1] << 16)));
}
