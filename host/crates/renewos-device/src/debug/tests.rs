// SPDX-License-Identifier: GPL-3.0-only

use super::{
    protocol::{encode, *},
    screen::SELECTED_TEXT_VIEW,
    *,
};
use std::{cell::RefCell, collections::VecDeque, rc::Rc};

type Request = (u8, u8, u16, u16, usize);

#[derive(Default)]
struct Device {
    info: Vec<u8>,
    /// Readable regions: base address and contents.
    memory: Vec<(u32, Vec<u8>)>,
    screens: VecDeque<Vec<u8>>,
    /// Replies to other IN requests, by request.
    replies: Vec<(u8, Vec<u8>)>,
    requests: Vec<Request>,
    fail_requests: Vec<usize>,
}

#[derive(Clone, Default)]
struct Fake(Rc<RefCell<Device>>);

impl Fake {
    fn new(info: Vec<u8>) -> Self {
        let fake = Self::default();
        fake.0.borrow_mut().info = info;
        fake
    }

    fn reply(&self, request: u8, bytes: Vec<u8>) {
        self.0.borrow_mut().replies.push((request, bytes));
    }

    fn map(&self, base: u32, bytes: Vec<u8>) {
        self.0.borrow_mut().memory.push((base, bytes));
    }

    fn debugger(&self) -> Debugger {
        let debugger = Debugger::with_transport(Box::new(self.clone())).unwrap();
        self.0.borrow_mut().requests.clear();
        debugger
    }

    fn requests(&self, request: u8) -> Vec<Request> {
        let device = self.0.borrow();
        device
            .requests
            .iter()
            .copied()
            .filter(|r| r.1 == request)
            .collect()
    }
}

impl Transport for Fake {
    fn read(&mut self, ty: u8, req: u8, val: u16, idx: u16, data: &mut [u8]) -> Result<usize> {
        let mut device = self.0.borrow_mut();
        device.requests.push((ty, req, val, idx, data.len()));
        if device.fail_requests.contains(&device.requests.len()) {
            return Err(invalid("injected read failure"));
        }
        assert_eq!(ty, VENDOR_IN);
        let reply = match req {
            INFO if device.info.is_empty() => {
                return Err(crate::Error::Usb {
                    operation: "debug request",
                    source: rusb::Error::Pipe,
                })
            }
            INFO => device.info.clone(),
            READ => {
                let address = u32::from(val) | u32::from(idx) << 16;
                let found = device
                    .memory
                    .iter()
                    .enumerate()
                    .find_map(|(i, (base, bytes))| {
                        Some((
                            i,
                            bytes.get(address.checked_sub(*base)? as usize..)?.to_vec(),
                        ))
                    });
                match found {
                    Some((i, bytes)) => {
                        let base = device.memory[i].0;
                        if device.memory[i + 1..]
                            .iter()
                            .any(|(other, _)| *other == base)
                        {
                            device.memory.remove(i);
                        }
                        bytes
                    }
                    None => {
                        return Err(crate::Error::Usb {
                            operation: "debug request",
                            source: rusb::Error::Pipe,
                        })
                    }
                }
            }
            SCREEN_DATA => device.screens.pop_front().expect("Unexpected SCREEN_DATA"),
            other => {
                let index = device
                    .replies
                    .iter()
                    .position(|(request, _)| *request == other)
                    .unwrap_or_else(|| panic!("Unexpected IN request {other:#x}"));
                let reply = device.replies[index].1.clone();
                if device.replies[index + 1..]
                    .iter()
                    .any(|(request, _)| *request == other)
                {
                    device.replies.remove(index);
                }
                reply
            }
        };
        let n = reply.len().min(data.len());
        data[..n].copy_from_slice(&reply[..n]);
        Ok(n)
    }

    fn write(&mut self, ty: u8, req: u8, val: u16, idx: u16, data: &[u8]) -> Result<usize> {
        assert_eq!(ty, VENDOR_OUT);
        let mut device = self.0.borrow_mut();
        device.requests.push((ty, req, val, idx, data.len()));
        if device.fail_requests.contains(&device.requests.len()) {
            return Err(invalid("injected write failure"));
        }
        Ok(data.len())
    }
}

fn put16(b: &mut [u8], at: usize, v: u16) {
    b[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

fn put32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn file_device(totals: &[u32]) -> Fake {
    let mut info = encode::info(64);
    put32(&mut info, 56, 2);
    let device = Fake::new(info);
    for &total in totals {
        let mut status = vec![0; 12];
        put32(&mut status, 0, 2);
        put32(&mut status, 8, total);
        device.reply(FILE_STATUS, status);
    }
    device
}

#[test]
fn install_checks_every_byte_even_with_a_short_final_block() {
    let input: Vec<u8> = (0..69).collect();
    for corrupt in [false, true] {
        let device = file_device(&[0, 64, 69, 69, 69, 64, 69, 69]);
        device.reply(FILE_DATA, input[..64].to_vec());
        let mut tail = input[64..].to_vec();
        if corrupt {
            tail[4] ^= 1;
        }
        device.reply(FILE_DATA, tail);
        let mut verified = 0;
        let result = device
            .debugger()
            .install_file("/RenewOS/Data/test", &input, |p| {
                if p.stage == "readback" {
                    verified = p.completed;
                }
            });
        assert_eq!(verified, if corrupt { 64 } else { 69 });
        if corrupt {
            assert!(result
                .unwrap_err()
                .to_string()
                .contains("Readback mismatch"));
        } else {
            assert_eq!(result.unwrap(), 69);
        }
    }
}

#[test]
fn commit_progress_is_negotiated_monotonic_and_never_replaces_readback() {
    for enabled in [false, true] {
        let device = file_device(&[0, 3]);
        if enabled {
            put32(&mut device.0.borrow_mut().info, 56, 2 | 8);
        }
        for (phase, bytes) in [(1, 3), (2, 45), (2, 45), (2, 8), (3, 30), (4, 2), (5, 3)] {
            device.reply(FILE_STATUS, words(&[1, phase, bytes]));
        }
        device.reply(FILE_STATUS, words(&[2, 0, 3]));
        device.reply(FILE_DATA, b"abc".to_vec());
        let mut seen = Vec::new();
        device
            .debugger()
            .install_file("/RenewOS/test", b"abc", |p| {
                seen.push((p.stage, p.completed, p.total));
            })
            .unwrap();
        let mut expected = vec![("upload", 3, 3)];
        if enabled {
            expected.extend([
                ("verify-stage", 3, 3),
                ("backup", 45, 0),
                ("verify-backup", 30, 0),
                ("write", 2, 3),
                ("verify", 3, 3),
            ]);
        }
        expected.push(("readback", 3, 3));
        assert_eq!(seen, expected);
    }
}

#[test]
fn recovery_progress_does_not_turn_a_failed_commit_into_success() {
    let device = file_device(&[0, 3]);
    put32(&mut device.0.borrow_mut().info, 56, 2 | 8);
    device.reply(FILE_STATUS, words(&[1, 6, 21]));
    device.reply(FILE_STATUS, words(&[1, 7, 21]));
    device.reply(FILE_STATUS, words(&[3, -1003i32 as u32, 3]));
    let mut stages = Vec::new();
    let error = device
        .debugger()
        .install_file("/RenewOS/test", b"abc", |p| stages.push(p.stage))
        .unwrap_err();
    assert_eq!(stages, ["upload", "restore", "verify-restore"]);
    assert!(error.to_string().contains("hash mismatch"));
    assert!(device
        .requests(FILE_DATA)
        .iter()
        .all(|req| req.0 == VENDOR_OUT));
}

#[test]
fn reset_stops_when_the_bootloader_would_see_hold_or_buttons() {
    for status in [3, 4, 5] {
        let mut info = encode::info(4096);
        put32(&mut info, 56, 6);
        let device = Fake::new(info);
        device.reply(RESET_CHECK, vec![status]);
        assert!(device.debugger().reset().is_err());
        assert!(device.requests(RESET).is_empty());
    }
}

#[test]
fn bad_write_count_aborts_before_commit() {
    let device = file_device(&[0, 63, 63]);
    let result = device.debugger().put_file("/RenewOS/test", &[0; 65], drop);
    assert!(result.unwrap_err().to_string().contains("expected 64"));
    let commands = device.requests(FILE_CMD);
    assert_eq!(commands.iter().map(|r| r.2).collect::<Vec<_>>(), [4]);
}

#[test]
fn readback_rejects_missing_bytes_and_oversized_files() {
    let device = file_device(&[4, 4]);
    device.reply(FILE_DATA, vec![1, 2, 3]);
    assert!(device
        .debugger()
        .get_file("/RenewOS/test")
        .unwrap_err()
        .to_string()
        .contains("Short read"));
    let device = file_device(&[u32::MAX]);
    assert!(device.debugger().get_file("/RenewOS/test").is_err());
    assert!(device
        .requests(FILE_DATA)
        .iter()
        .all(|req| req.0 == VENDOR_OUT));
}

#[test]
fn rollback_files_are_read_only_even_with_verified_transfers() {
    for path in [
        "/Reprise/boot_stage.txt",
        "/Revola/Data/baseline",
        "/RenewOS/previous/test",
    ] {
        let device = file_device(&[3, 3, 3]);
        device.reply(FILE_DATA, b"log".to_vec());
        assert_eq!(device.debugger().get_file(path).unwrap(), b"log");
        let device = file_device(&[]);
        assert!(device.debugger().put_file(path, b"x", drop).is_err());
        assert!(device.requests(FILE_DATA).is_empty());
    }
}

#[test]
fn scrobbler_export_is_read_only_and_matches_an_exact_path() {
    let path = "/.scrobbler.log";
    let device = file_device(&[3, 3, 3]);
    device.reply(FILE_DATA, b"log".to_vec());
    assert_eq!(device.debugger().get_file(path).unwrap(), b"log");
    for device in [file_device(&[]), Fake::new(encode::info(4096))] {
        assert!(device.debugger().put_file(path, b"", drop).is_err());
        assert!(device.debugger().install_file(path, b"x", drop).is_err());
        assert!(device.debugger().get_file("/.scrobbler.log.bak").is_err());
        assert!(device
            .debugger()
            .get_file("/.scrobbler.log/../file")
            .is_err());
        assert!(device.requests(FILE_DATA).is_empty());
    }
}

#[test]
fn invalid_destinations_and_legacy_installs_fail_before_any_write() {
    let device = file_device(&[]);
    for path in [
        "/Music/t",
        "/Reprise/Data/x",
        "/Revola/Extensions/a.rvx",
        "/RenewOS/Previous/Firmware/active.bin",
        "/RenewOS/System/usb-debug.rvx",
        "/RenewOS/Firmware/active.bin",
        "/RenewOS/a/../t",
        "/RenewOS//x",
        "/RenewOS/t\0",
        "/RenewOS/dir\\t",
        "/RenewOS/Firmware/renewos.bin",
        "/RenewOS/Extensions/bad.rvx",
        "/RenewOS/x.rvbak",
    ] {
        assert!(device.debugger().install_file(path, b"x", drop).is_err());
        assert!(device.requests(FILE_DATA).is_empty());
    }
    let legacy = Fake::new(encode::info(4096));
    assert!(legacy
        .debugger()
        .install_file("/RenewOS/x", b"x", drop)
        .is_err());
    assert!(legacy.requests(FILE_DATA).is_empty());
}

#[test]
fn live_boot_log_reads_only_the_committed_prefix() {
    let mut info = encode::info(512);
    let base = 0x0800_1000;
    put32(&mut info, 60, base);
    assert_eq!(Info::parse(&info).unwrap().boot_log, None);
    put32(&mut info, 56, 16);
    for used in [7, 8193, u32::MAX] {
        let d = Fake::new(info.clone());
        d.map(base, [words(&[used]), b"reload\npartial".to_vec()].concat());
        let result = d.debugger().boot_log();
        if used == 7 {
            assert_eq!(result.unwrap(), b"reload\n");
        } else {
            assert!(result.is_err());
            assert_eq!(d.requests(READ).len(), 1);
        }
        assert!(d.requests(FILE_DATA).is_empty());
    }
}

#[test]
fn info_reply_is_parsed_and_checked() {
    let mut b = encode::info(512);
    for (at, v) in [
        (8, 0x0205),
        (12, 42),
        (24, 20 << 20),
        (28, 3 << 20),
        (32, 0x0800_1000),
    ] {
        put32(&mut b, at, v);
    }
    for (i, v) in [0, 4, 8, 0x2c, 0x30, 0x34].into_iter().enumerate() {
        put16(&mut b, 36 + i * 2, v);
    }
    assert_eq!(
        Info::parse(&b).unwrap(),
        Info {
            version: PROTOCOL_VERSION,
            firmware_id: 0x0205,
            core_build: 42,
            max_transfer: 512,
            display_base: 0x3890_0000,
            heap_total: 20 << 20,
            heap_free: 3 << 20,
            extensions: 0x0800_1000,
            record: RecordLayout {
                next: 0,
                owner: 4,
                file: 8,
                live: 0x2c,
                peak: 0x30,
                failure: 0x34,
            },
            clock_hz: 1_000_000,
            disk_mode: false,
            file_readback: false,
            reset_check: false,
            commit_progress: false,
            boot_log: None,
        }
    );
    put32(&mut b, 56, 1);
    assert!(Info::parse(&b).unwrap().disk_mode);

    let mut bad_magic = encode::info(512);
    bad_magic[0] = b'X';
    let mut bad_version = encode::info(512);
    put16(&mut bad_version, 4, PROTOCOL_VERSION + 1);
    for (reply, message) in [
        (Vec::new(), "No USB Debug reply"),
        (bad_magic, "No USB Debug reply"),
        (
            encode::info(512)[..INFO_SIZE - 1].to_vec(),
            "No USB Debug reply",
        ),
        (bad_version, "protocol 3"),
        (encode::info(32), "Implausible transfer limit"),
        (encode::info(0x10001), "Implausible transfer limit"),
    ] {
        let error = Debugger::with_transport(Box::new(Fake::new(reply)))
            .err()
            .unwrap()
            .to_string();
        assert!(error.contains(message), "{error}");
    }
}

#[test]
fn reads_are_split_at_the_transfer_limit() {
    let fake = Fake::new(encode::info(64));
    let bytes: Vec<u8> = (0..150).map(|i| i as u8).collect();
    fake.map(0x0801_fff0, bytes.clone());
    let mut debugger = fake.debugger();

    assert_eq!(debugger.read(0x0801_fff0, 150).unwrap(), bytes);
    assert_eq!(
        fake.requests(READ),
        [
            (VENDOR_IN, READ, 0xfff0, 0x0801, 64),
            (VENDOR_IN, READ, 0x0030, 0x0802, 64),
            (VENDOR_IN, READ, 0x0070, 0x0802, 22),
        ]
    );
    assert_eq!(debugger.read_u32(0x0801_fff4).unwrap(), 0x0706_0504);

    let error = debugger.read(0x0801_fff0, 151).unwrap_err().to_string();
    assert!(error.contains("0x08020070: 22 of 23 bytes"), "{error}");
    let error = debugger.read(0x0900_0000, 4).unwrap_err().to_string();
    assert!(
        error.contains("0x09000000: USB debug request: Pipe error"),
        "{error}"
    );
}

#[test]
fn writes_set_the_address_then_send_one_word_per_request() {
    let fake = Fake::new(encode::info(64));
    let mut debugger = fake.debugger();

    debugger
        .write(0x0800_0004, &[1, 2, 3, 4, 5, 6, 7, 8])
        .unwrap();
    assert_eq!(
        fake.0.borrow().requests,
        [
            (VENDOR_OUT, SET_ADDRESS, 0x0004, 0x0800, 0),
            (VENDOR_OUT, WRITE32, 0x0201, 0x0403, 0),
            (VENDOR_OUT, WRITE32, 0x0605, 0x0807, 0),
        ]
    );

    fake.0.borrow_mut().requests.clear();
    assert!(debugger.write(0x0800_0002, &[0; 4]).is_err());
    assert!(debugger.write(0x0800_0000, &[0; 6]).is_err());
    assert!(fake.0.borrow().requests.is_empty());
}

fn wheel_info() -> Vec<u8> {
    let mut info = encode::info(64);
    let firmware = u32::from_str_radix(
        &crate::firmware::current().inputs["osos.bin"].sha256[..8],
        16,
    )
    .unwrap();
    put32(&mut info, 8, firmware);
    info
}

fn wheel(position: u32, reported: u32, pending: bool) -> Vec<u8> {
    let mut b = vec![0; WHEEL_STATE_REPORTED_POSITION + 4];
    put32(&mut b, WHEEL_STATE_POSITION, position);
    put32(&mut b, WHEEL_STATE_REPORTED_POSITION, reported);
    b[WHEEL_STATE_NOTIFY_PENDING] = u8::from(pending);
    b
}

#[test]
fn scroll_waits_for_new_motion_and_ui_consumption_before_lifting() {
    let fake = Fake::new(wheel_info());
    for state in [
        wheel(0, 0, false), // before injection
        wheel(0, 0, false), // wheel task has not processed the touch
        wheel(8, 0, true),  // UI has not consumed the motion
        wheel(8, 8, true),  // notification has not cleared
        wheel(8, 8, false),
    ] {
        fake.map(ADDR_WHEEL_STATE, state);
    }
    let mut debugger = fake.debugger();
    debugger.scroll(1).unwrap();
    assert_eq!(fake.requests(READ).len(), 5);
    let requests = fake.0.borrow();
    assert_eq!(
        requests.requests.last(),
        Some(&(VENDOR_OUT, INPUT, INPUT_LIFT, 0, 0))
    );
    assert_eq!(
        fake.requests(INPUT),
        [
            (VENDOR_OUT, INPUT, INPUT_TOUCH, 0, 0),
            (VENDOR_OUT, INPUT, INPUT_TOUCH, 8, 0),
            (VENDOR_OUT, INPUT, INPUT_LIFT, 0, 0),
        ]
    );
}

#[test]
fn scroll_lifts_and_reports_unconsumed_motion() {
    let fake = Fake::new(wheel_info());
    fake.map(ADDR_WHEEL_STATE, wheel(0, 0, false));
    let mut debugger = fake.debugger();
    let error = debugger.scroll(1).unwrap_err().to_string();
    assert!(error.contains("did not consume"), "{error}");
    assert_eq!(
        fake.requests(INPUT).last(),
        Some(&(VENDOR_OUT, INPUT, INPUT_LIFT, 0, 0))
    );
}

#[test]
fn scroll_rejects_unknown_firmware_before_injecting() {
    let fake = Fake::new(encode::info(64));
    let mut debugger = fake.debugger();
    assert!(debugger.scroll(1).is_err());
    assert!(fake.0.borrow().requests.is_empty());
}

#[test]
fn stability_requires_a_second_matching_capture_before_timeout() {
    let fake = Fake::new(encode::info(512));
    fake.0.borrow_mut().screens.extend([
        encode::screen(&[]),
        encode::screen(&[]),
        encode::screen(&[]),
    ]);
    let mut debugger = fake.debugger();
    let (last, stable) = debugger.wait_stable(Duration::ZERO).unwrap();
    assert!(!stable);
    assert_eq!(last.state, "other");
    let (screen, stable) = debugger.wait_stable(Duration::from_secs(2)).unwrap();
    assert!(stable);
    assert_eq!(screen, last);
}

#[test]
fn screen_waits_for_the_capture_and_describes_it() {
    let fake = Fake::new(encode::info(512));
    let text = |text: &str, top, left, right, view_class| DrawnText {
        text: text.into(),
        top,
        left,
        bottom: top + 21,
        right,
        color: 0,
        view_class,
    };
    let mut pending = encode::screen(&[]);
    put16(&mut pending, 4, 0);
    let captured = encode::screen(&[
        text("Settings", 2, 6, 113, 1),
        text("About", 23, 5, 154, 1),
        text("Shuffle", 48, 5, 154, SELECTED_TEXT_VIEW),
        text("Off", 48, 107, 154, 1),
    ]);
    fake.0.borrow_mut().screens.extend([pending, captured]);
    let mut debugger = fake.debugger();

    let screen = debugger.screen().unwrap();
    assert_eq!(fake.requests(SCREEN), [(VENDOR_OUT, SCREEN, 0, 0, 0)]);
    assert_eq!(fake.requests(SCREEN_DATA).len(), 2);
    assert_eq!((screen.state, screen.title.as_str()), ("list", "Settings"));
    assert_eq!(screen.selected, Some(1));
    assert_eq!(
        screen.rows[1],
        Row {
            index: 1,
            label: "Shuffle".into(),
            value: Some("Off".into()),
            selected: true,
        }
    );

    let mut bad = encode::screen(&[text("Settings", 2, 6, 113, 1)]);
    put32(&mut bad, 8, 13);
    fake.0.borrow_mut().screens.push_back(bad);
    assert!(debugger.screen().is_err());
}

#[test]
fn heap_walks_the_extension_records() {
    const HEAD: u32 = 0x0800_1000;
    let mut info = encode::info(512);
    for (at, v) in [(24, 0x0140_0000), (28, 0x0030_0000), (32, HEAD)] {
        put32(&mut info, at, v);
    }
    for (i, v) in [0, 4, 8, 0x2c, 0x30, 0x34].into_iter().enumerate() {
        put16(&mut info, 36 + i * 2, v);
    }
    let record = |next: u32, owner: u32, file: &str, live: u32, peak: u32, failure: u8| {
        let mut b = vec![0; 0x38];
        for (at, v) in [(0, next), (4, owner), (0x2c, live), (0x30, peak)] {
            put32(&mut b, at, v);
        }
        b[8..8 + file.len()].copy_from_slice(file.as_bytes());
        b[0x34] = failure;
        b
    };
    let fake = Fake::new(info);
    fake.map(HEAD, 0x0800_2000u32.to_le_bytes().to_vec());
    fake.map(
        0x0800_2000,
        record(0x0800_3000, 1, "usb-debug", 4096, 8192, 0),
    );
    fake.map(0x0800_3000, record(0, 2, &"x".repeat(33), 0, 512, 3));
    let mut debugger = fake.debugger();

    let heap = debugger.heap().unwrap();
    assert_eq!(fake.requests(INFO).len(), 1);
    assert_eq!(
        fake.requests(READ),
        [
            (VENDOR_IN, READ, 0x1000, 0x0800, 4),
            (VENDOR_IN, READ, 0x2000, 0x0800, 0x38),
            (VENDOR_IN, READ, 0x3000, 0x0800, 0x38),
        ]
    );
    assert_eq!(
        heap,
        HeapReport {
            total: 0x0140_0000,
            free: 0x0030_0000,
            extensions: vec![
                ExtensionHeap {
                    file: "usb-debug".into(),
                    owner: 1,
                    live: 4096,
                    peak: 8192,
                    failure: 0,
                },
                ExtensionHeap {
                    file: "x".repeat(33),
                    owner: 2,
                    live: 0,
                    peak: 512,
                    failure: 3,
                },
            ],
        }
    );

    put32(&mut fake.0.borrow_mut().info, 32, 0);
    assert!(debugger.heap().unwrap().extensions.is_empty());
    assert_eq!(fake.requests(READ).len(), 3);
}

fn words(values: &[u32]) -> Vec<u8> {
    values.iter().flat_map(|v| v.to_le_bytes()).collect()
}

#[test]
fn samples_carry_their_time() {
    let mut b = words(&[2, 5]);
    b.extend(words(&[
        0x0800_1000,
        0x0800_2000,
        100,
        0x0800_1004,
        0x0800_2004,
        110,
    ]));
    let (samples, dropped) = parse_samples(&b).unwrap();
    assert_eq!(dropped, 5);
    assert_eq!(
        samples[1],
        Sample {
            pc: 0x0800_1004,
            lr: 0x0800_2004,
            time: 110
        }
    );
    assert!(parse_samples(&b[..b.len() - 1]).is_err());
}

#[test]
fn instruments_parse_and_send_their_arguments() {
    let fake = Fake::new(encode::info(512));
    fake.reply(CLOCK, words(&[123_456]));
    fake.reply(BOOT, words(&[2_000_000, 0, 2_400_000, 7, 8]));
    fake.reply(HEAP_STATS, words(&[10, 300, 200, 400, 20 << 20]));
    fake.reply(
        STACK,
        words(&[0x0900_0000, 0x2_0000, 0x0901_f000, 0x0901_e000]),
    );
    let mut debugger = fake.debugger();

    assert_eq!(debugger.clock().unwrap(), 123_456);
    let boot = debugger.boot_times().unwrap();
    assert_eq!(
        (
            boot.entry,
            boot.first_idle,
            boot.flush_at_boot,
            boot.flush_written
        ),
        (2_000_000, 2_400_000, 7, 8)
    );
    let heap = debugger.heap_stats().unwrap();
    assert_eq!((heap.samples, heap.min, heap.max), (10, 200, 400));
    let stack = debugger.stack(true).unwrap();
    assert_eq!(stack.used(), 0x2000);
    assert_eq!(fake.requests(STACK)[0].2, 1);

    debugger.heap_watch(50).unwrap();
    debugger.fault(Fault::SoftwareAbort).unwrap();
    debugger.flush(Some(25)).unwrap();
    debugger.flush(None).unwrap();
    debugger.reset().unwrap();
    assert_eq!(fake.requests(HEAP_WATCH)[0].2, 50);
    assert_eq!(fake.requests(FAULT)[0].2, 2);
    let flushes = fake.requests(FLUSH);
    assert_eq!((flushes[0].2, flushes[0].3), (FLUSH_THEN_RESET, 25));
    assert_eq!((flushes[1].2, flushes[1].3), (0, 0));
    assert_eq!(fake.requests(RESET).len(), 1);
}

#[test]
fn inconsistent_stack_replies_are_refused() {
    assert!(parse_stack(&words(&[0x0900_0000, 0x2_0000, 0x0901_f000, 0x0902_0000])).is_err());
    assert!(parse_stack(&words(&[0x0900_0000, 0x2_0000])).is_err());
}

#[test]
fn site_ids_match_the_core() {
    // From the generated rv_sites.h.
    assert_eq!(site_id("TextView_DrawString_entry"), 0x5258_7f80);
    assert_eq!(site_id("UI_DisplayPreparedLayout_call"), 0xd21f_3e6a);
}

#[test]
fn timings_and_events_parse() {
    let mut b = words(&[2]);
    b.extend(words(&[
        0x5258_7f80,
        124,
        50_583,
        174,
        1279,
        0x7986_a911,
        24,
        417,
        2,
        117,
    ]));
    let timings = parse_timings(&b).unwrap();
    assert_eq!(timings.len(), 2);
    assert_eq!(
        timings[0],
        SiteTiming {
            site: 0x5258_7f80,
            calls: 124,
            total: 50_583,
            min: 174,
            max: 1279
        }
    );
    assert!(parse_timings(&words(&[3, 0, 0, 0, 0, 0])).is_err());

    let mut b = words(&[2, 1]);
    b.extend(words(&[
        100,
        event_kind::FLUSH_BEGIN,
        44,
        200,
        event_kind::FLUSH_END,
        1,
    ]));
    let (events, dropped) = parse_event_log(&b).unwrap();
    assert_eq!(dropped, 1);
    assert_eq!(
        events[1],
        Event {
            time: 200,
            kind: event_kind::FLUSH_END,
            argument: 1
        }
    );
    assert!(parse_event_log(&b[..b.len() - 4]).is_err());
}

#[test]
fn event_monitor_stops_on_clock_drain_and_stop_failures() {
    for failed in [vec![2], vec![3], vec![2, 3], vec![4]] {
        let fake = Fake::new(encode::info(512));
        fake.reply(CLOCK, words(&[10]));
        fake.reply(EVENT_LOG, words(&[0, 0]));
        let mut debugger = fake.debugger();
        fake.0.borrow_mut().fail_requests = failed.clone();
        let error = debugger
            .record_events(64, Duration::ZERO)
            .unwrap_err()
            .to_string();
        assert_eq!(fake.requests(EVENTS).last().unwrap().2, 0);
        assert_eq!(error.contains("injected read failure"), failed[0] != 4);
        assert_eq!(
            error.contains("may still be active"),
            failed[0] == 4 || failed.len() == 2
        );
    }
}

#[test]
fn event_monitor_returns_final_drain_after_stopping() {
    let fake = Fake::new(encode::info(512));
    fake.reply(CLOCK, words(&[10]));
    fake.reply(EVENT_LOG, words(&[1, 2, 11, event_kind::LOAD_BEGIN, 42]));
    let (start, events, dropped) = fake.debugger().record_events(64, Duration::ZERO).unwrap();
    assert_eq!((start, events[0].argument, dropped), (10, 42, 2));
    assert_eq!(fake.requests(EVENTS).last().unwrap().2, 0);
}

#[test]
fn hold_and_site_timing_send_their_arguments() {
    let fake = Fake::new(encode::info(512));
    let mut debugger = fake.debugger();
    debugger.hold(Hold::Unlocked).unwrap();
    let mut timing = vec![0; 24];
    put32(&mut timing, 0, 1);
    put32(&mut timing, 4, 0x5258_7f80);
    fake.reply(TIMINGS, timing);
    assert!(debugger.time_site(Some(0x5258_7f80)).unwrap());
    fake.0.borrow_mut().replies.clear();
    fake.reply(TIMINGS, vec![0; 4]);
    assert!(debugger.time_site(None).unwrap());
    debugger.events(64).unwrap();
    assert_eq!(fake.requests(HOLD)[0].2, 2);
    let sites = fake.requests(TIME_SITE);
    assert_eq!((sites[0].2, sites[0].3), (0x7f80, 0x5258));
    assert_eq!((sites[1].2, sites[1].3), (0, 0));
    assert_eq!(fake.requests(EVENTS)[0].2, 64);
}

#[test]
fn site_timing_waits_for_registration_before_sending_the_next_site() {
    let fake = Fake::new(encode::info(512));
    let mut first = vec![0; 24];
    put32(&mut first, 0, 1);
    put32(&mut first, 4, 17);
    let mut both = first.clone();
    both.resize(44, 0);
    put32(&mut both, 0, 2);
    put32(&mut both, 24, 23);
    for reply in [
        vec![0; 4],
        first.clone(),
        first,
        both.clone(),
        both,
        vec![0; 4],
    ] {
        fake.reply(TIMINGS, reply);
    }
    let mut debugger = fake.debugger();
    assert!(debugger.time_site(Some(17)).unwrap());
    assert!(debugger.time_site(Some(23)).unwrap());
    assert!(debugger.time_site(None).unwrap());
    let requests: Vec<_> = fake
        .0
        .borrow()
        .requests
        .iter()
        .map(|request| request.1)
        .collect();
    assert_eq!(
        requests,
        [TIME_SITE, TIMINGS, TIMINGS, TIME_SITE, TIMINGS, TIMINGS, TIME_SITE, TIMINGS, TIMINGS]
    );
}

#[test]
fn timing_session_stops_after_registration_and_collection_failures() {
    for failed in [2, 3] {
        let fake = Fake::new(encode::info(512));
        let mut debugger = fake.debugger();
        fake.0.borrow_mut().fail_requests = vec![failed];
        if failed == 3 {
            let mut timing = vec![0; 24];
            put32(&mut timing, 0, 1);
            put32(&mut timing, 4, 17);
            fake.reply(TIMINGS, timing);
        }
        fake.reply(TIMINGS, vec![0; 4]);
        let error = debugger.time_sites(&[17], Duration::ZERO).unwrap_err();
        assert_eq!(error.to_string(), "injected read failure");
        assert_eq!(fake.requests(TIME_SITE).last().unwrap().2, 0);
    }
}

#[test]
fn timing_session_reports_both_collection_and_cleanup_errors() {
    let fake = Fake::new(encode::info(512));
    let mut debugger = fake.debugger();
    let mut timing = vec![0; 24];
    put32(&mut timing, 0, 1);
    put32(&mut timing, 4, 17);
    fake.reply(TIMINGS, timing);
    fake.0.borrow_mut().fail_requests = vec![3, 4];
    let error = debugger
        .time_sites(&[17], Duration::ZERO)
        .unwrap_err()
        .to_string();
    assert!(error.contains("injected read failure"), "{error}");
    assert!(
        error.contains("Timing may still be active: injected write failure"),
        "{error}"
    );
}

#[test]
fn timing_session_requires_stop_acknowledgment() {
    let fake = Fake::new(encode::info(512));
    let mut debugger = fake.debugger();
    let mut timing = vec![0; 24];
    put32(&mut timing, 0, 1);
    put32(&mut timing, 4, 17);
    fake.reply(TIMINGS, timing);
    let error = debugger
        .time_sites(&[17], Duration::ZERO)
        .unwrap_err()
        .to_string();
    assert!(
        error.contains("Timing may still be active: stop request timed out"),
        "{error}"
    );
}

#[test]
fn timing_session_returns_results_after_cleanup() {
    let fake = Fake::new(encode::info(512));
    let mut debugger = fake.debugger();
    let mut timing = vec![0; 24];
    put32(&mut timing, 0, 1);
    put32(&mut timing, 4, 17);
    fake.reply(TIMINGS, timing.clone());
    fake.reply(TIMINGS, timing);
    fake.reply(TIMINGS, vec![0; 4]);
    let result = debugger.time_sites(&[17], Duration::ZERO).unwrap();
    assert_eq!(result[0].site, 17);
    assert_eq!(fake.requests(TIME_SITE).last().unwrap().2, 0);
}

#[test]
fn disk_mode_waits_until_info_reports_it() {
    let mut info = encode::info(512);
    put32(&mut info, 56, 1);
    let fake = Fake::new(encode::info(512));
    let mut debugger = fake.debugger();
    fake.0.borrow_mut().info = info;
    debugger.set_disk_mode(true).unwrap();
    assert_eq!(fake.requests(DISK_MODE)[0].2, 1);
    assert!(debugger.info().disk_mode);
}
