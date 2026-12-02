use std::ffi::c_void;
use std::ptr;
use std::time::Duration;

use esp_idf_svc::hal::task::queue::Queue;
use esp_idf_svc::sys::{self, rmt_channel_handle_t, rmt_rx_done_event_data_t};
use log::info;
use redbridge_core::{ErrorCode, Result, Timings, fail};

use super::RESOLUTION_HZ;
use crate::esp::{check, ticks};

#[derive(Debug, Clone, Copy)]
pub struct ReceiverConfig {
    pub gpio: i32,
    /// The original ESP32 cannot refill RX memory during a frame, so this caps the
    /// longest frame. 384 symbols (6 of the 8 blocks) fits AC remotes of ~190 bits.
    pub mem_block_symbols: usize,
    /// A silence longer than this ends the frame. Must stay below 32.7 ms at 1 MHz.
    pub idle_threshold_us: u32,
    /// Pulses shorter than this are treated as noise. The ESP32 filter caps out near 3 µs.
    pub glitch_filter_ns: u32,
    /// Receiver modules pull the line low while they see a carrier.
    pub active_low: bool,
}

impl ReceiverConfig {
    pub fn new(gpio: i32) -> Self {
        Self { gpio, mem_block_symbols: 384, idle_threshold_us: 30_000, glitch_filter_ns: 1_250, active_low: true }
    }
}

/// Captures IR frames from a demodulating receiver module (TSOP38238 or similar) via RMT.
/// Used from one task at a time (`IrLearner` serialises access).
pub struct IrReceiver {
    channel: rmt_channel_handle_t,
    /// Symbol counts of completed receptions, posted from the RMT interrupt. Boxed so its
    /// address, which the interrupt holds, never moves.
    events: Box<Queue<usize>>,
    config: ReceiverConfig,
    /// RMT writes received symbols here; see `IrTransmitter::symbols` for the layout.
    buffer: Vec<u32>,
    armed: bool,
}

// The RMT channel is owned exclusively by this value and only used through `&mut self`.
unsafe impl Send for IrReceiver {}

impl IrReceiver {
    pub fn new(config: ReceiverConfig) -> Result<Self> {
        if config.idle_threshold_us > 32_000 {
            return fail(ErrorCode::InvalidArgument, "idle threshold must be at most 32 ms");
        }
        let channel_config = sys::rmt_rx_channel_config_t {
            gpio_num: config.gpio,
            clk_src: sys::soc_periph_rmt_clk_src_t_RMT_CLK_SRC_DEFAULT,
            resolution_hz: RESOLUTION_HZ,
            mem_block_symbols: config.mem_block_symbols,
            ..Default::default()
        };
        let mut channel = ptr::null_mut();
        check(unsafe { sys::rmt_new_rx_channel(&channel_config, &mut channel) }, "rmt_new_rx_channel")?;

        // From here on Drop cleans up.
        let rx = Self {
            channel,
            events: Box::new(Queue::new(1)),
            config,
            buffer: vec![0; config.mem_block_symbols],
            armed: false,
        };
        let callbacks = sys::rmt_rx_event_callbacks_t { on_recv_done: Some(on_receive_done) };
        let ctx = ptr::from_ref::<Queue<usize>>(&rx.events).cast_mut().cast::<c_void>();
        check(
            unsafe { sys::rmt_rx_register_event_callbacks(channel, &callbacks, ctx) },
            "rmt_rx_register_event_callbacks",
        )?;
        check(unsafe { sys::rmt_enable(channel) }, "rmt_enable")?;
        info!("IR receiver on GPIO {}", config.gpio);
        Ok(rx)
    }

    /// Cancels any pending reception and drops frames that arrived before this call.
    pub fn reset(&mut self) {
        if self.armed {
            // Disabling aborts the pending reception; re-enable so the next receive() can arm.
            unsafe {
                sys::rmt_disable(self.channel);
                sys::rmt_enable(self.channel);
            }
            self.armed = false;
        }
        unsafe { sys::xQueueGenericReset(self.events.as_raw(), 0) };
    }

    /// Waits for the next frame. Returns `ErrorCode::Timeout` if none arrives in time.
    pub fn receive(&mut self, timeout: Duration) -> Result<Timings> {
        if !self.armed {
            let config = sys::rmt_receive_config_t {
                signal_range_min_ns: self.config.glitch_filter_ns,
                signal_range_max_ns: self.config.idle_threshold_us * 1000,
                ..Default::default()
            };
            let bytes = self.buffer.len() * size_of::<u32>();
            check(
                unsafe { sys::rmt_receive(self.channel, self.buffer.as_mut_ptr().cast(), bytes, &config) },
                "rmt_receive",
            )?;
            self.armed = true;
        }
        let Some((count, _)) = self.events.recv_front(ticks(timeout)) else {
            return fail(ErrorCode::Timeout, "no IR signal received");
        };
        self.armed = false;
        Ok(to_timings(&self.buffer[..count.min(self.buffer.len())], self.config.active_low))
    }
}

impl Drop for IrReceiver {
    fn drop(&mut self) {
        unsafe {
            sys::rmt_disable(self.channel);
            sys::rmt_del_channel(self.channel);
        }
    }
}

/// Runs in the RMT interrupt: hands the symbol count to the waiting task.
unsafe extern "C" fn on_receive_done(
    _channel: rmt_channel_handle_t,
    event: *const rmt_rx_done_event_data_t,
    ctx: *mut c_void,
) -> bool {
    let events = unsafe { &*ctx.cast::<Queue<usize>>() };
    let count = unsafe { (*event).num_symbols };
    events.send_back(count, 0).unwrap_or(false)
}

/// Flattens symbols to level runs, merging neighbours with the same level and dropping the
/// zero-length terminator. The frame then starts at the first mark.
fn to_timings(symbols: &[u32], active_low: bool) -> Timings {
    let mark_level = if active_low { 0 } else { 1 };
    let mut out: Timings = Vec::with_capacity(symbols.len() * 2);
    let mut last_level = 2; // none yet
    let mut add = |level: u32, duration: u32| {
        if duration == 0 {
            return;
        }
        if out.is_empty() && level != mark_level {
            return; // leading idle
        }
        match out.last_mut() {
            Some(last) if level == last_level => *last = (u32::from(*last) + duration).min(0xFFFF) as u16,
            _ => {
                out.push(duration as u16);
                last_level = level;
            }
        }
    };
    for &symbol in symbols {
        add((symbol >> 15) & 1, symbol & 0x7FFF);
        add((symbol >> 31) & 1, (symbol >> 16) & 0x7FFF);
    }
    // A trailing space is the idle gap, not part of the frame.
    if !out.is_empty() && out.len().is_multiple_of(2) {
        out.pop();
    }
    out
}
