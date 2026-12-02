//! Sends queued IR presses from its own task, so HomeKit and HTTP handlers return
//! immediately even when a menu sequence takes several seconds.

use std::sync::mpsc::{Receiver, SyncSender, TrySendError, sync_channel};
use std::time::Duration;

use esp_idf_svc::hal::task::thread::ThreadSpawnConfiguration;
use log::{error, info};
use redbridge_core::{Error, ErrorCode, Press, Result, fail};

use crate::ir::IrTransmitter;

const QUEUE_DEPTH: usize = 8;
const STACK_BYTES: usize = 6144;
/// Above HAP and httpd, so timing between presses stays steady.
const PRIORITY: u8 = 6;
const FRAME_GAP: Duration = Duration::from_millis(40);

pub struct Job {
    /// For logs, e.g. "Living Room Fan: Rotation speed 75".
    pub label: String,
    pub presses: Vec<Press>,
    pub frame_repeat: u8,
}

/// Owns the IR emitter. Jobs run strictly in submission order, one at a time.
pub struct IrExecutor {
    jobs: SyncSender<Job>,
}

impl IrExecutor {
    pub fn start(transmitter: IrTransmitter) -> Result<Self> {
        let (jobs, queue) = sync_channel(QUEUE_DEPTH);
        let io = |e: &dyn std::fmt::Display| Error::new(ErrorCode::Io, format!("cannot start IR task: {e}"));
        ThreadSpawnConfiguration { name: Some(c"ir_exec"), priority: PRIORITY, ..Default::default() }
            .set()
            .map_err(|e| io(&e))?;
        let spawned = std::thread::Builder::new().stack_size(STACK_BYTES).spawn(move || run(transmitter, queue));
        ThreadSpawnConfiguration::default().set().map_err(|e| io(&e))?;
        spawned.map_err(|e| io(&e))?;
        Ok(Self { jobs })
    }

    /// Queues a job. Fails with `ErrorCode::Busy` when the queue is full.
    pub fn submit(&self, job: Job) -> Result<()> {
        if job.presses.is_empty() {
            return Ok(());
        }
        match self.jobs.try_send(job) {
            Ok(()) => Ok(()),
            Err(TrySendError::Full(_)) => fail(ErrorCode::Busy, "IR queue is full, try again in a moment"),
            Err(TrySendError::Disconnected(_)) => fail(ErrorCode::Io, "IR task has stopped"),
        }
    }
}

fn run(mut transmitter: IrTransmitter, queue: Receiver<Job>) {
    for job in queue {
        info!("{}: sending {} presses", job.label, job.presses.len());
        for press in &job.presses {
            if let Err(e) = transmitter.send(&press.signal, job.frame_repeat, FRAME_GAP) {
                error!("{}: '{}' failed: {e}", job.label, press.command_name);
                break; // later presses would land in the wrong menu state
            }
            if press.wait_ms > 0 {
                std::thread::sleep(Duration::from_millis(press.wait_ms.into()));
            }
        }
    }
}
