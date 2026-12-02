//! The single owner of all devices. Every change (from HomeKit, the web API, or a state
//! correction) goes through here, gets validated, persisted, and announced to the listener.

use std::collections::BTreeSet;
use std::sync::{Mutex, MutexGuard, PoisonError};
use std::time::Duration;

use esp_idf_svc::timer::{EspTaskTimerService, EspTimer};
use log::{info, warn};
use redbridge_core::device::{generate_id, validate};
use redbridge_core::planner::{expand, plan};
use redbridge_core::{AccessoryType, AssumedState, Device, ErrorCode, Plan, Request, Result, Sequence, fail};

use crate::esp;
use crate::executor::{IrExecutor, Job};
use crate::store::DeviceStore;

const STATE_FLUSH_DELAY: Duration = Duration::from_secs(5);
const MAX_DEVICES: usize = 32;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Change {
    Added,
    /// Name, room, commands or bindings changed.
    Updated,
    Removed,
    /// Assumed state changed. Not raised for HomeKit's own writes.
    StateChanged,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Origin {
    HomeKit,
    Api,
}

/// Called after a change is committed, without the registry lock held.
pub type Listener = Box<dyn Fn(Change, &Device) + Send + Sync>;
pub type Edit<'a> = &'a mut dyn FnMut(&mut Device) -> Result<()>;

struct Inner {
    devices: Vec<Device>,
    store: DeviceStore,
    // Assumed state changes on every HomeKit tap; batch those writes to spare the flash.
    dirty: BTreeSet<String>,
    flush_timer: Option<EspTimer<'static>>,
}

impl Inner {
    fn find(&mut self, id: &str) -> Option<&mut Device> {
        self.devices.iter_mut().find(|d| d.id == id)
    }

    fn mark_state_dirty(&mut self, id: &str) {
        self.dirty.insert(id.to_owned());
        if let Some(timer) = &self.flush_timer
            && !timer.is_scheduled().unwrap_or(false)
        {
            let _ = timer.after(STATE_FLUSH_DELAY);
        }
    }
}

pub struct DeviceRegistry {
    inner: Mutex<Inner>,
    executor: IrExecutor,
    listener: Listener,
}

fn not_found<T>(id: &str) -> Result<T> {
    fail(ErrorCode::NotFound, format!("device '{id}' does not exist"))
}

impl DeviceRegistry {
    /// Loads the stored devices. The registry lives for the rest of the program.
    pub fn start(store: DeviceStore, executor: IrExecutor, listener: Listener) -> Result<&'static Self> {
        let mut devices = store.load_all();
        devices.sort_by(|a, b| a.name.cmp(&b.name));
        let registry: &'static Self = Box::leak(Box::new(Self {
            inner: Mutex::new(Inner { devices, store, dirty: BTreeSet::new(), flush_timer: None }),
            executor,
            listener,
        }));
        let timer = EspTaskTimerService::new()
            .and_then(|service| service.timer(move || registry.flush_state()))
            .map_err(|e| esp::error(e.code(), "state flush timer"))?;
        registry.lock().flush_timer = Some(timer);
        Ok(registry)
    }

    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn notify(&self, change: Change, device: &Device) {
        (self.listener)(change, device);
    }

    pub fn list(&self) -> Vec<Device> {
        self.lock().devices.clone()
    }

    pub fn get(&self, id: &str) -> Option<Device> {
        self.lock().find(id).cloned()
    }

    pub fn create(&self, name: String, room: String, kind: AccessoryType) -> Result<Device> {
        let mut d = Device { name, room, kind, ..Device::default() };
        {
            let mut inner = self.lock();
            if inner.devices.len() >= MAX_DEVICES {
                return fail(ErrorCode::Conflict, format!("RedBridge supports up to {MAX_DEVICES} devices"));
            }
            d.id = loop {
                let id = generate_id(&mut esp::random);
                if inner.find(&id).is_none() {
                    break id;
                }
            };
            validate(&d)?;
            inner.store.save(&d)?;
            inner.devices.push(d.clone());
        }
        info!("created {} '{}'", d.id, d.name);
        self.notify(Change::Added, &d);
        Ok(d)
    }

    /// Applies `edit` to a copy, validates it, then commits and saves. The id and type cannot change.
    pub fn update(&self, id: &str, edit: Edit<'_>) -> Result<Device> {
        let updated = {
            let mut inner = self.lock();
            let Some(current) = inner.find(id) else { return not_found(id) };
            let mut updated = current.clone();
            edit(&mut updated)?;
            if updated.id != current.id || updated.kind != current.kind {
                return fail(ErrorCode::InvalidArgument, "a device's id and type cannot change");
            }
            validate(&updated)?;
            inner.store.save(&updated)?;
            *inner.find(id).unwrap() = updated.clone();
            inner.dirty.remove(id); // just saved, state included
            updated
        };
        self.notify(Change::Updated, &updated);
        Ok(updated)
    }

    pub fn remove(&self, id: &str) -> Result<()> {
        let removed = {
            let mut inner = self.lock();
            let Some(index) = inner.devices.iter().position(|d| d.id == id) else { return not_found(id) };
            inner.store.remove(id)?;
            inner.dirty.remove(id);
            inner.devices.remove(index)
        };
        info!("removed {} '{}'", removed.id, removed.name);
        self.notify(Change::Removed, &removed);
        Ok(())
    }

    /// Plans and queues a HomeKit-style request, then commits the new assumed state.
    pub fn perform(&self, id: &str, request: &Request, origin: Origin) -> Result<Plan> {
        let (result, snapshot) = {
            let mut inner = self.lock();
            let Some(d) = inner.find(id) else { return not_found(id) };
            let p = plan(d, request)?;
            // Queue first: if the emitter is backed up, the state must not claim it was sent.
            self.executor.submit(Job {
                label: format!("{}: {}", d.name, request.describe()),
                presses: p.presses.clone(),
                frame_repeat: d.frame_repeat,
            })?;
            let changed = d.state != p.next;
            if changed {
                d.state = p.next.clone();
            }
            let snapshot = d.clone();
            if changed {
                inner.mark_state_dirty(id);
            }
            (p, snapshot)
        };
        if origin != Origin::HomeKit {
            self.notify(Change::StateChanged, &snapshot);
        }
        Ok(result)
    }

    /// Sends a sequence without touching the assumed state (the UI's Test button).
    pub fn test(&self, id: &str, sequence: &Sequence) -> Result<()> {
        let mut inner = self.lock();
        let Some(d) = inner.find(id) else { return not_found(id) };
        let presses = expand(d, sequence)?;
        self.executor.submit(Job { label: format!("{}: test", d.name), presses, frame_repeat: d.frame_repeat })
    }

    /// Overrides the assumed state without sending anything, after the physical remote was used.
    pub fn correct_state(&self, id: &str, state: AssumedState) -> Result<Device> {
        let snapshot = {
            let mut inner = self.lock();
            let Some(d) = inner.find(id) else { return not_found(id) };
            d.state = state;
            let snapshot = d.clone();
            inner.mark_state_dirty(id);
            snapshot
        };
        self.notify(Change::StateChanged, &snapshot);
        Ok(snapshot)
    }

    fn flush_state(&self) {
        let mut inner = self.lock();
        let dirty = std::mem::take(&mut inner.dirty);
        for id in dirty {
            if let Some(d) = inner.devices.iter().find(|d| d.id == id)
                && let Err(e) = inner.store.save(d)
            {
                warn!("could not save state of {id}: {e}");
            }
        }
    }
}
