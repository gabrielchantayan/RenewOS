// SPDX-License-Identifier: GPL-3.0-only
//! Host side of the USB Debug extension: memory, input, screenshots, heap,
//! PC samples and screen descriptions over vendor control requests on EP0.
//!
//! Only device-recipient control transfers are used and no interface is
//! claimed, so the mass-storage driver can keep the iPod's interfaces.

mod display;
mod files;
mod protocol;
mod screen;
mod symbols;
#[cfg(test)]
mod tests;

pub use display::{png, HEIGHT, WIDTH};
pub use protocol::{
    event_kind, site_id, BootTimes, DrawnText, Event, HeapStats, Info, RecordLayout, Sample,
    SiteTiming, StackMark, EVENT_BYTES, EVENT_HEADER, SAMPLES_HEADER, SAMPLE_BYTES,
};
pub use screen::{Row, Screen};

use crate::{
    dfu::Transport,
    invalid,
    usb::{candidates, context, usb_error},
    DeviceSelector, Result,
};
use protocol::*;
use serde::Serialize;
use std::{
    thread::sleep,
    time::{Duration, Instant},
};
use symbols::*;

const NORMAL_MODE: u16 = 0x1261;
const TIMEOUT: Duration = Duration::from_secs(1);
const FILE_TIMEOUT: Duration = Duration::from_secs(5);

fn timeout(request: u8) -> Duration {
    match request {
        FILE_CMD | FILE_DATA | FILE_STATUS => FILE_TIMEOUT,
        _ => TIMEOUT,
    }
}
/// Wheel positions per injected movement; list rows also depend on the carried remainder.
const STEP_POSITIONS: u16 = 8;
const WHEEL_POSITIONS: u16 = 96;
/// Time the wheel task needs to see each injected position on its own; two
/// positions it sees together count as a touch at the second.
const STEP_PAUSE: Duration = Duration::from_millis(100);
/// List accumulators speed up motion that follows earlier motion within 400 ms
/// and count it once per row only after a 400 ms pause, so steps go that far
/// apart.
const STEP_INTERVAL: Duration = Duration::from_millis(450);
const PRESS_HOLD: Duration = Duration::from_millis(80);
const ROOT_TITLE: &str = "iPod";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Button {
    Center = 0x1,
    Next = 0x2,
    Previous = 0x4,
    Play = 0x8,
    Menu = 0x10,
}

impl std::str::FromStr for Button {
    type Err = String;
    fn from_str(s: &str) -> std::result::Result<Self, String> {
        Ok(match s.to_ascii_lowercase().as_str() {
            "center" | "select" => Self::Center,
            "next" | "forward" => Self::Next,
            "previous" | "prev" | "back" => Self::Previous,
            "play" | "pause" => Self::Play,
            "menu" => Self::Menu,
            _ => {
                return Err(format!(
                    "Unknown button {s}; use menu, select, play, previous or next"
                ))
            }
        })
    }
}

/// What FAULT raises on the UI task.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Fault {
    UndefinedInstruction = 1,
    SoftwareAbort = 2,
    DataAbort = 3,
}

impl std::str::FromStr for Fault {
    type Err = String;
    fn from_str(s: &str) -> std::result::Result<Self, String> {
        match s.to_ascii_lowercase().as_str() {
            "undefined" => Ok(Self::UndefinedInstruction),
            "abort" => Ok(Self::SoftwareAbort),
            "data" => Ok(Self::DataAbort),
            _ => Err(format!("Unknown fault {s}; use undefined, abort or data")),
        }
    }
}

/// The hold switch as HOLD sets it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Hold {
    /// Back to the real switch.
    Release = 0,
    Locked = 1,
    Unlocked = 2,
}

impl std::str::FromStr for Hold {
    type Err = String;
    fn from_str(s: &str) -> std::result::Result<Self, String> {
        match s.to_ascii_lowercase().as_str() {
            "on" | "locked" => Ok(Self::Locked),
            "off" | "unlocked" => Ok(Self::Unlocked),
            "release" => Ok(Self::Release),
            _ => Err(format!("Unknown hold state {s}; use on, off or release")),
        }
    }
}

/// Bytes an extension holds, from the core's records.
#[derive(Clone, Debug, PartialEq, Eq, Serialize)]
pub struct ExtensionHeap {
    pub file: String,
    pub owner: u32,
    pub live: u32,
    pub peak: u32,
    pub failure: u8,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize)]
pub struct HeapReport {
    pub total: u32,
    pub free: u32,
    pub extensions: Vec<ExtensionHeap>,
}

struct Libusb(rusb::DeviceHandle<rusb::Context>);

impl Transport for Libusb {
    fn read(&mut self, ty: u8, req: u8, val: u16, idx: u16, data: &mut [u8]) -> Result<usize> {
        self.0
            .read_control(ty, req, val, idx, data, timeout(req))
            .map_err(|e| usb_error(request_name(req), e))
    }

    fn write(&mut self, ty: u8, req: u8, val: u16, idx: u16, data: &[u8]) -> Result<usize> {
        self.0
            .write_control(ty, req, val, idx, data, timeout(req))
            .map_err(|e| usb_error(request_name(req), e))
    }
}

pub struct Debugger {
    transport: Box<dyn Transport>,
    info: Info,
    port: Option<(u8, Vec<u8>)>,
    /// When the last injected wheel step was sent.
    last_step: Option<Instant>,
}

fn after_cleanup<T>(result: Result<T>, cleanup: Result<()>) -> Result<T> {
    match (result, cleanup) {
        (Ok(value), Ok(())) => Ok(value),
        (Err(error), Ok(())) | (Ok(_), Err(error)) => Err(error),
        (Err(error), Err(cleanup)) => Err(invalid(format!("{error}; {cleanup}"))),
    }
}

impl Debugger {
    /// Open the selected iPod, or the only one in normal mode, and read INFO.
    pub fn open(selector: Option<DeviceSelector>) -> Result<Self> {
        Self::open_at(selector, None)
    }

    fn open_at(selector: Option<DeviceSelector>, port: Option<&(u8, Vec<u8>)>) -> Result<Self> {
        let context = context()?;
        let mut found: Vec<_> = candidates(&context)?
            .into_iter()
            .filter(|(_, info)| {
                info.product_id == NORMAL_MODE
                    && selector.is_none_or(|s| s == info.selector)
                    && port.is_none_or(|(bus, path)| {
                        *bus == info.selector.bus && *path == info.port_path
                    })
            })
            .collect();
        if found.len() != 1 {
            return Err(invalid(format!(
                "Expected one iPod in normal mode (05ac:1261), found {}",
                found.len()
            )));
        }
        let (device, info) = found.remove(0);
        let handle = device
            .open()
            .map_err(|e| usb_error("open (check USB permissions)", e))?;
        let mut debugger = Self::with_transport(Box::new(Libusb(handle)))?;
        if !info.port_path.is_empty() && info.port_path != crate::usb::UNKNOWN_PORT {
            debugger.port = Some((info.selector.bus, info.port_path));
        }
        Ok(debugger)
    }

    pub(crate) fn with_transport(mut transport: Box<dyn Transport>) -> Result<Self> {
        let info = read_info(transport.as_mut())?;
        Ok(Self {
            transport,
            info,
            port: None,
            last_step: None,
        })
    }

    pub fn info(&self) -> &Info {
        &self.info
    }

    /// Read INFO again; heap figures in it are current as of the request.
    pub fn refresh(&mut self) -> Result<&Info> {
        self.info = read_info(self.transport.as_mut())?;
        Ok(&self.info)
    }

    pub fn read(&mut self, address: u32, length: usize) -> Result<Vec<u8>> {
        let mut out = vec![0; length];
        let block = self.info.max_transfer as usize;
        for (i, chunk) in out.chunks_mut(block).enumerate() {
            let at = address
                .checked_add((i * block) as u32)
                .ok_or_else(|| invalid("Read wraps the address space"))?;
            let n = chunk.len();
            let (value, index) = split(at);
            // The device stalls READ outside the memory it allows.
            let got = self
                .transport
                .read(VENDOR_IN, READ, value, index, chunk)
                .map_err(|e| {
                    invalid(format!(
                        "Read at {at:#010x}: {e}; the address may be outside readable memory"
                    ))
                })?;
            if got != n {
                return Err(invalid(format!(
                    "Read at {at:#010x}: {got} of {n} bytes; the address may be outside readable memory"
                )));
            }
        }
        Ok(out)
    }

    /// Include completed post-USB imports without waking storage or writing
    /// diagnostics after the UI takes over. Older cores only have the file.
    pub fn boot_log(&mut self) -> Result<Vec<u8>> {
        let Some(base) = self.info.boot_log else {
            return self.get_file("/Reprise/boot_stage.txt");
        };
        if !(0x0800_0000..=0x0c00_0000 - 8196).contains(&base) || base % 4 != 0 {
            return Err(invalid("Boot transcript outside device memory"));
        }
        let used = self.read_u32(base)?;
        if used > 8192 {
            return Err(invalid("Boot transcript full; restart before measuring"));
        }
        self.read(base + 4, used as usize)
    }

    pub fn read_u32(&mut self, address: u32) -> Result<u32> {
        let b = self.read(address, 4)?;
        Ok(u32::from_le_bytes(b.try_into().unwrap()))
    }

    /// Write whole words from `address` (word aligned).
    pub fn write(&mut self, address: u32, bytes: &[u8]) -> Result<()> {
        if !address.is_multiple_of(4) || !bytes.len().is_multiple_of(4) {
            return Err(invalid("Writes are whole aligned words"));
        }
        let (value, index) = split(address);
        self.out(SET_ADDRESS, value, index)?;
        for word in bytes.as_chunks::<4>().0 {
            let (value, index) = split(u32::from_le_bytes(*word));
            self.out(WRITE32, value, index)?;
        }
        Ok(())
    }

    pub fn buttons(&mut self, mask: u16) -> Result<()> {
        self.out(INPUT, INPUT_BUTTONS, mask)
    }

    pub fn press(&mut self, button: Button) -> Result<()> {
        self.press_for(button, PRESS_HOLD)
    }

    pub fn long_press(&mut self, button: Button) -> Result<()> {
        self.press_for(button, Duration::from_millis(1250))
    }

    fn press_for(&mut self, button: Button, duration: Duration) -> Result<()> {
        self.buttons(button as u16)?;
        sleep(duration);
        self.buttons(0)?;
        sleep(STEP_PAUSE);
        Ok(())
    }

    /// Inject wheel movements: positive is clockwise (down a list).
    /// Apple carries a remainder, so a movement is not necessarily one row.
    pub fn scroll(&mut self, steps: i32) -> Result<()> {
        if steps == 0 {
            return Ok(());
        }
        let firmware = u32::from_str_radix(
            &crate::firmware::current().inputs["osos.bin"].sha256[..8],
            16,
        )
        .expect("valid pinned firmware fingerprint");
        if self.info.firmware_id != firmware {
            return Err(invalid(
                "Wheel synchronization requires the pinned Apple firmware",
            ));
        }
        let mut position: u16 = 0;
        self.out(INPUT, INPUT_TOUCH, position)?;
        let result = (|| {
            sleep(STEP_PAUSE);
            for _ in 0..steps.unsigned_abs() {
                if let Some(last) = self.last_step {
                    sleep(STEP_INTERVAL.saturating_sub(last.elapsed()));
                }
                let (previous, _, _) = self.wheel_state()?;
                position = if steps > 0 {
                    (position + STEP_POSITIONS) % WHEEL_POSITIONS
                } else {
                    (position + WHEEL_POSITIONS - STEP_POSITIONS) % WHEEL_POSITIONS
                };
                self.out(INPUT, INPUT_TOUCH, position)?;
                self.last_step = Some(Instant::now());
                self.wait_wheel(previous, Duration::from_secs(2))?;
            }
            Ok(())
        })();
        let lift = self.out(INPUT, INPUT_LIFT, 0);
        result?;
        lift?;
        sleep(STEP_PAUSE);
        Ok(())
    }

    fn wheel_state(&mut self) -> Result<(u32, u32, bool)> {
        let b = self.read(ADDR_WHEEL_STATE, WHEEL_STATE_REPORTED_POSITION + 4)?;
        let word = |at| u32::from_le_bytes(b[at..at + 4].try_into().unwrap());
        Ok((
            word(WHEEL_STATE_POSITION),
            word(WHEEL_STATE_REPORTED_POSITION),
            b[WHEEL_STATE_NOTIFY_PENDING] != 0,
        ))
    }

    fn wait_wheel(&mut self, previous: u32, timeout: Duration) -> Result<()> {
        let deadline = Instant::now() + timeout;
        loop {
            let (position, reported, pending) = self.wheel_state()?;
            // Lift resets the reported position and discards unread motion.
            if position != previous && position == reported && !pending {
                return Ok(());
            }
            if Instant::now() >= deadline {
                return Err(invalid("The UI did not consume the wheel movement"));
            }
            sleep(Duration::from_millis(20));
        }
    }

    /// The composited screen as 320x240 RGB.
    pub fn screenshot(&mut self) -> Result<Vec<u8>> {
        let registers = self.read(self.info.display_base, display::REGISTER_BYTES)?;
        display::composite(&registers, |address, n| self.read(address, n))
    }

    pub fn heap(&mut self) -> Result<HeapReport> {
        let info = self.refresh()?.clone();
        let layout = info.record;
        let span = [
            layout.next,
            layout.owner,
            layout.live,
            layout.peak,
            layout.failure,
        ]
        .into_iter()
        .map(|o| o as usize + 4)
        .chain([layout.file as usize + 33])
        .max()
        .unwrap();
        let mut extensions = Vec::new();
        let mut record = if info.extensions == 0 {
            0
        } else {
            self.read_u32(info.extensions)?
        };
        while record != 0 && extensions.len() < 256 {
            let b = self.read(record, span)?;
            let word =
                |o: u16| u32::from_le_bytes(b[o as usize..o as usize + 4].try_into().unwrap());
            let name = &b[layout.file as usize..layout.file as usize + 33];
            let end = name.iter().position(|&c| c == 0).unwrap_or(name.len());
            extensions.push(ExtensionHeap {
                file: String::from_utf8_lossy(&name[..end]).into_owned(),
                owner: word(layout.owner),
                live: word(layout.live),
                peak: word(layout.peak),
                failure: b[layout.failure as usize],
            });
            record = word(layout.next);
        }
        Ok(HeapReport {
            total: info.heap_total,
            free: info.heap_free,
            extensions,
        })
    }

    /// Start PC sampling at `rate` Hz into a ring of `entries` samples.
    pub fn profile_start(&mut self, rate: u16, entries: u16) -> Result<()> {
        if rate == 0 || entries == 0 {
            return Err(invalid("Rate and ring size must be nonzero"));
        }
        self.out(PROFILE, rate, entries)
    }

    pub fn profile_stop(&mut self) -> Result<()> {
        self.out(PROFILE, 0, 0)
    }

    /// Drain samples; returns them and how many the ring dropped.
    pub fn samples(&mut self) -> Result<(Vec<Sample>, u32)> {
        let mut b = vec![0; self.info.max_transfer as usize];
        let n = self.transport.read(VENDOR_IN, SAMPLES, 0, 0, &mut b)?;
        parse_samples(&b[..n])
    }

    /// The device's clock, in `info().clock_hz` ticks; wraps.
    pub fn clock(&mut self) -> Result<u32> {
        parse_clock(&self.read_reply(CLOCK, 0, 4)?)
    }

    pub fn boot_times(&mut self) -> Result<BootTimes> {
        parse_boot(&self.read_reply(BOOT, 0, 20)?)
    }

    /// Sample Apple's free heap every `period_ms` from now on; 0 stops.
    pub fn heap_watch(&mut self, period_ms: u16) -> Result<()> {
        self.out(HEAP_WATCH, period_ms, 0)
    }

    pub fn heap_stats(&mut self) -> Result<HeapStats> {
        parse_heap_stats(&self.read_reply(HEAP_STATS, 0, 20)?)
    }

    /// The UI stack's watermark; with `refill`, the device refills the stack
    /// at its next UI timer tick, after this reply.
    pub fn stack(&mut self, refill: bool) -> Result<StackMark> {
        parse_stack(&self.read_reply(STACK, refill as u16, 16)?)
    }

    pub fn fault(&mut self, fault: Fault) -> Result<()> {
        self.out(FAULT, fault as u16, 0)
    }

    /// Check the boot controls on capable firmware, then request a warm reset.
    pub fn reset(&mut self) -> Result<()> {
        if self.info.disk_mode {
            return Err(invalid("Turn Disk Mode off before resetting the iPod"));
        }
        if self.info.reset_check {
            self.out(RESET_CHECK, 0, 0)?;
            let deadline = Instant::now() + Duration::from_secs(5);
            loop {
                sleep(Duration::from_millis(25));
                let mut status = [0];
                let n = self
                    .transport
                    .read(VENDOR_IN, RESET_CHECK, 0, 0, &mut status)?;
                if n != 1 {
                    return Err(invalid("Short RESET_CHECK reply"));
                }
                match status[0] {
                    1 if Instant::now() < deadline => continue,
                    1 => return Err(invalid("Reset preflight timed out")),
                    2 => break,
                    3 => {
                        return Err(invalid(
                            "Unlock the physical Hold switch before resetting; Hold boots Apple OS",
                        ))
                    }
                    4 => return Err(invalid("Release all click wheel buttons before resetting")),
                    _ => return Err(invalid("Could not check the iPod's physical boot controls")),
                }
            }
        }
        self.out(RESET, self.info.reset_check as u16, 0)
    }

    /// Store the next FLUSH sequence number and flush the settings; with
    /// `reset_after` (100 µs units), reset that long after the flush began, or
    /// as soon as it returns for 0.
    pub fn flush(&mut self, reset_after: Option<u16>) -> Result<()> {
        match reset_after {
            None => self.out(FLUSH, 0, 0),
            Some(delay) => self.out(FLUSH, FLUSH_THEN_RESET, delay),
        }
    }

    /// Time a core site from the device's next UI timer tick; `None` stops
    /// timing every site. Returns false if the requested state was not observed.
    pub fn time_site(&mut self, site: Option<u32>) -> Result<bool> {
        let (value, index) = split(site.unwrap_or(0));
        self.out(TIME_SITE, value, index)?;
        // The device has one pending TIME_SITE slot. Wait for the UI task to
        // consume it before another request can overwrite it.
        let deadline = Instant::now() + Duration::from_secs(2);
        loop {
            let timings = self.timings()?;
            let applied = match site {
                Some(id) => timings.iter().any(|timing| timing.site == id),
                None => timings.is_empty(),
            };
            if applied || Instant::now() >= deadline {
                return Ok(applied);
            }
            sleep(Duration::from_millis(20));
        }
    }

    /// Collect site timings and stop all timing hooks, including on failure.
    /// Unsupported sites are absent from the returned records. Registration
    /// stops at the first unacknowledged request because the device has one slot.
    pub fn time_sites(&mut self, sites: &[u32], duration: Duration) -> Result<Vec<SiteTiming>> {
        let result = (|| {
            for site in sites {
                if !self.time_site(Some(*site))? {
                    break;
                }
            }
            sleep(duration);
            self.timings()
        })();
        let cleanup = match self.time_site(None) {
            Ok(true) => Ok(()),
            Ok(false) => Err(invalid(
                "Timing may still be active: stop request timed out",
            )),
            Err(error) => Err(invalid(format!("Timing may still be active: {error}"))),
        };
        after_cleanup(result, cleanup)
    }

    pub fn timings(&mut self) -> Result<Vec<SiteTiming>> {
        parse_timings(&self.read_reply(TIMINGS, 0, 4 + 8 * 20)?)
    }

    /// Start the event log with room for `entries`; 0 stops it.
    pub fn events(&mut self, entries: u16) -> Result<()> {
        self.out(EVENTS, entries, 0)
    }

    /// Drain the event log; returns the events and how many it dropped.
    pub fn event_log(&mut self) -> Result<(Vec<Event>, u32)> {
        let n = self.info.max_transfer as usize;
        parse_event_log(&self.read_reply(EVENT_LOG, 0, n)?)
    }

    /// Return the initial clock, events and dropped count. Drain even quiet
    /// logs to renew the device lease; stop on every exit, including CLOCK errors.
    pub fn record_events(
        &mut self,
        entries: u16,
        duration: Duration,
    ) -> Result<(u32, Vec<Event>, u32)> {
        if entries == 0 {
            return Err(invalid("Event ring size must be nonzero"));
        }
        let result = (|| {
            self.events(entries)?;
            let start = self.clock()?;
            let deadline = Instant::now() + duration;
            let mut all = Vec::new();
            let mut dropped = 0u32;
            loop {
                sleep(
                    Duration::from_millis(250)
                        .min(deadline.saturating_duration_since(Instant::now())),
                );
                let (events, lost) = self.event_log()?;
                dropped = dropped.saturating_add(lost);
                all.extend(events);
                if Instant::now() >= deadline {
                    return Ok((start, all, dropped));
                }
            }
        })();
        let cleanup = self
            .events(0)
            .map_err(|e| invalid(format!("Event logging may still be active: {e}")));
        after_cleanup(result, cleanup)
    }

    pub fn hold(&mut self, hold: Hold) -> Result<()> {
        self.out(HOLD, hold as u16, 0)
    }

    /// Set Disk Mode as Settings > USB Debug does, then wait until INFO
    /// reports it.
    pub fn set_disk_mode(&mut self, on: bool) -> Result<()> {
        match self.out(DISK_MODE, on as u16, 0) {
            Err(crate::Error::Usb {
                source: rusb::Error::Pipe,
                ..
            }) => {
                return Err(invalid(
                    "No Disk Mode reply. Turn on Debugging in Settings > USB Debug, or install a newer USB Debug.",
                ))
            }
            result => result?,
        }
        let deadline = Instant::now() + Duration::from_secs(5);
        loop {
            sleep(Duration::from_millis(50));
            if self.refresh()?.disk_mode == on {
                return Ok(());
            }
            if Instant::now() > deadline {
                return Err(invalid("Disk Mode did not change within 5 s"));
            }
        }
    }

    /// Reopen the same physical port after a reset. USB addresses can change;
    /// when no port path is available, require a single normal-mode iPod.
    pub fn reconnect(mut self, timeout: Duration) -> Result<Self> {
        let deadline = Instant::now() + timeout;
        // RESET is queued on the UI task. A client reopening after a fixed
        // sleep can mistake the old session for a boot if reset was cancelled.
        let disconnect = deadline.min(Instant::now() + Duration::from_secs(10));
        while self.clock().is_ok() {
            if Instant::now() >= disconnect {
                return Err(invalid(
                    "iPod stayed online after reset; check physical Hold and release all buttons",
                ));
            }
            sleep(Duration::from_millis(100));
        }
        let port = self.port;
        drop(self.transport);
        loop {
            match Self::open_at(None, port.as_ref()) {
                Ok(debugger) => return Ok(debugger),
                Err(e) if Instant::now() > deadline => {
                    return Err(invalid(format!(
                        "The iPod did not answer within {} s of the reset: {e}",
                        timeout.as_secs()
                    )))
                }
                Err(_) => sleep(Duration::from_millis(500)),
            }
        }
    }

    /// Capture the strings of the next full redraw and describe the screen.
    pub fn drawn(&mut self) -> Result<Vec<DrawnText>> {
        self.out(SCREEN, 0, 0)?;
        let deadline = Instant::now() + Duration::from_secs(3);
        let mut b = vec![0; self.info.max_transfer as usize];
        loop {
            sleep(Duration::from_millis(30));
            let n = self.transport.read(VENDOR_IN, SCREEN_DATA, 0, 0, &mut b)?;
            if let Some(texts) = parse_screen(&b[..n])? {
                return Ok(texts);
            }
            if Instant::now() > deadline {
                return Err(invalid("The UI did not redraw within 3 s"));
            }
        }
    }

    pub fn screen(&mut self) -> Result<Screen> {
        Ok(screen::describe(&self.drawn()?))
    }

    /// Press a button until the screen changes (up to three tries); returns the
    /// screen once it has settled, as a push draws more than one frame.
    pub fn press_verified(&mut self, button: Button) -> Result<Screen> {
        let before = self.screen()?;
        for _ in 0..3 {
            self.press(button)?;
            let after = self.wait_change(&before, Duration::from_secs(2))?;
            if after != before {
                let (screen, settled) = self.wait_stable(Duration::from_secs(2))?;
                return if settled {
                    Ok(screen)
                } else {
                    Err(crate::Error::TimedOut(format!(
                        "{button:?}: screen changed but did not settle within 2 s"
                    )))
                };
            }
        }
        Err(invalid(format!(
            "{button:?}: screen unchanged after 3 presses"
        )))
    }

    pub fn wait_change(&mut self, from: &Screen, timeout: Duration) -> Result<Screen> {
        let deadline = Instant::now() + timeout;
        loop {
            let now = self.screen()?;
            if now != *from || Instant::now() > deadline {
                return Ok(now);
            }
            sleep(Duration::from_millis(100));
        }
    }

    /// Return the last capture and whether two captures at least 200 ms apart
    /// matched before the deadline. A capture alone is not evidence of stability.
    pub fn wait_stable(&mut self, timeout: Duration) -> Result<(Screen, bool)> {
        const INTERVAL: Duration = Duration::from_millis(200);
        let deadline = Instant::now() + timeout;
        let mut last = self.screen()?;
        while deadline.saturating_duration_since(Instant::now()) >= INTERVAL {
            sleep(INTERVAL);
            if Instant::now() >= deadline {
                break;
            }
            let now = self.screen()?;
            if now == last {
                return Ok((now, Instant::now() <= deadline));
            }
            last = now;
        }
        Ok((last, false))
    }

    /// Navigate by row labels from the main menu, e.g. "Settings/About".
    /// Returns the steps taken and the final screen.
    pub fn goto(&mut self, path: &str) -> Result<(Vec<String>, Screen)> {
        let mut steps = Vec::new();
        let mut screen = self.screen()?;
        for _ in 0..12 {
            if screen.title == ROOT_TITLE {
                break;
            }
            screen = self.press_verified(Button::Menu)?;
            steps.push(format!("menu -> '{}'", screen.title));
        }
        if screen.title != ROOT_TITLE {
            return Err(invalid("Could not reach the main menu"));
        }
        for label in path.split('/').filter(|s| !s.is_empty()) {
            self.scroll_to(label, &mut steps)?;
            screen = self.press_verified(Button::Center)?;
            steps.push(format!("select '{label}' -> '{}'", screen.title));
        }
        Ok((steps, screen))
    }

    fn scroll_to(&mut self, label: &str, steps: &mut Vec<String>) -> Result<Screen> {
        let mut screen = self.screen()?;
        let mut seen_bottom = false;
        let mut unchanged_direction = 0;
        let mut unchanged_steps = 0;
        for _ in 0..200 {
            let selected = screen.selected.unwrap_or(0);
            let direction: i32 = match screen.row(label) {
                Some(row) if row.selected => return Ok(screen),
                Some(row) => (row.index as i32 - selected as i32).signum(),
                // Not visible: search down, then up from the bottom.
                None if !seen_bottom => 1,
                None => -1,
            };
            let before = screen.clone();
            self.scroll(direction)?;
            // The preview changes independently; compare only list rows.
            let deadline = Instant::now() + Duration::from_secs(1);
            loop {
                screen = self.screen()?;
                if screen.rows != before.rows || Instant::now() > deadline {
                    break;
                }
                sleep(Duration::from_millis(100));
            }
            steps.push(format!(
                "{} -> {}",
                if direction > 0 { "down" } else { "up" },
                screen
                    .selected
                    .and_then(|i| screen.rows.get(i))
                    .map_or("?", |r| r.label.as_str())
            ));
            if screen.rows == before.rows {
                unchanged_steps = if direction == unchanged_direction {
                    unchanged_steps + 1
                } else {
                    1
                };
                unchanged_direction = direction;
                // A direction change or activation may consume one movement
                // without changing rows; two unchanged movements mark an end.
                if unchanged_steps >= 2 {
                    if seen_bottom && direction < 0 {
                        break;
                    }
                    seen_bottom = true;
                }
            } else {
                unchanged_steps = 0;
            }
        }
        Err(invalid(format!("No row '{label}' on '{}'", screen.title)))
    }

    fn read_reply(&mut self, request: u8, value: u16, length: usize) -> Result<Vec<u8>> {
        let mut b = vec![0; length];
        let n = self.transport.read(VENDOR_IN, request, value, 0, &mut b)?;
        b.truncate(n);
        Ok(b)
    }

    fn out(&mut self, request: u8, value: u16, index: u16) -> Result<()> {
        self.transport
            .write(VENDOR_OUT, request, value, index, &[])?;
        Ok(())
    }
}

fn read_info(transport: &mut dyn Transport) -> Result<Info> {
    let mut b = [0; INFO_SIZE];
    let n = match transport.read(VENDOR_IN, INFO, 0, 0, &mut b) {
        Err(crate::Error::Usb {
            source: rusb::Error::Pipe,
            ..
        }) => return Err(invalid(NO_REPLY)),
        result => result?,
    };
    Info::parse(&b[..n])
}
