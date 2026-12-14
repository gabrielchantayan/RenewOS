// SPDX-License-Identifier: GPL-3.0-only
//! Offline and read-only USB diagnostics for /RenewOS/boot_stage.txt.

use super::{print_json, read_bounded, BTreeMap, CliResult, Debugger, Serialize};
use serde::Deserialize;
use std::io::{self, Write};

const LOG_LIMIT: usize = 64 * 1024;

#[derive(Debug, PartialEq, Eq)]
pub(super) struct Options {
    pub log: Option<String>,
    pub baseline: Option<String>,
    pub boot_json: Option<String>,
    pub budget_ms: Option<u32>,
    pub menu_budget_ms: Option<u32>,
}

#[derive(Debug, Serialize)]
struct Import {
    start_ms: u32,
    elapsed_us: u64,
    apple_tracks: Option<u32>,
    tracks: u32,
    cache_hits: u32,
    // These measurements overlap: e.g. native work includes string handling.
    metrics: BTreeMap<&'static str, u32>,
}

#[derive(Debug, Default, Serialize)]
struct Trace {
    first_layout_ms: Option<u32>,
    imports: Vec<Import>,
}

// rvx_boot_log_pair prints two decimal counters separated by a slash. Keep
// units on each field: some pairs are counts, others count/time or time/time.
const PAIRS: &[(&str, &str, &str)] = &[
    ("TREE: DIR COUNT US", "dir_count", "dir_us"),
    ("TREE: STAT COUNT US", "stat_count", "stat_us"),
    ("TREE: FAT HIT COUNT US", "fat_hits", "fat_hit_us"),
    ("TREE: FAT MISS COUNT US", "fat_misses", "fat_miss_us"),
    ("CAT: LOAD WALK US", "load_us", "walk_us"),
    ("CAT: LOOKUP PARSE US", "lookup_us", "parse_us"),
    ("CAT: NATIVE SAVE US", "native_us", "save_us"),
    ("CAT: STR PATH US", "strings_us", "paths_us"),
    ("CAT: ALLOC LIST US", "alloc_us", "list_us"),
    ("CAT: UTF8 UTF16 US", "utf8_us", "utf16_us"),
    ("CAT: STR NEW REUSE", "strings_new", "strings_reused"),
    ("CAT: PARSED SKIPPED", "parsed", "skipped"),
    ("CAT: DUP PARTIAL", "duplicates", "partial_mask"),
];

fn timestamp_ms(text: &str) -> CliResult<u32> {
    let (sec, cs) = text
        .split_once('.')
        .ok_or("Expected [seconds.centiseconds]")?;
    if cs.len() != 2 || !cs.bytes().all(|b| b.is_ascii_digit()) {
        return Err("Invalid centiseconds in boot log".into());
    }
    Ok(u32::try_from(
        u64::from(sec.parse::<u32>()?) * 1000 + u64::from(cs.parse::<u32>()?) * 10,
    )?)
}

fn pair(text: &str) -> CliResult<(u32, u32)> {
    let (a, b) = text
        .split_once('/')
        .ok_or("Expected two counters in boot log")?;
    Ok((a.parse()?, b.parse()?))
}

fn parse_log(bytes: &[u8]) -> CliResult<Trace> {
    if bytes.len() > LOG_LIMIT {
        return Err("Boot log exceeds 64 KiB".into());
    }
    let mut trace = Trace::default();
    let mut apple_tracks = None;
    let mut started = None;
    let mut hits = None;
    let mut total_us = None;
    let mut metrics = BTreeMap::new();
    for line in std::str::from_utf8(bytes)?
        .lines()
        .filter(|s| !s.is_empty())
    {
        let (stamp, body) = line
            .strip_prefix('[')
            .and_then(|s| s.split_once("] "))
            .ok_or("Invalid boot log line")?;
        let ms = timestamp_ms(stamp)?;
        if let Some(count) = body.strip_prefix("11 LIB: APPLE TRACKS ") {
            apple_tracks = Some(count.parse()?);
        } else if body == "12 CAT: IMPORT START" {
            if started.replace(ms).is_some() {
                return Err("Unfinished import before next start".into());
            }
        } else if let Some(count) = body.strip_prefix("17 CAT: IMPORT DONE CNT ") {
            let start_ms = started.take().ok_or("Import end without start")?;
            let elapsed_ms = ms
                .checked_sub(start_ms)
                .ok_or("Import clock went backwards")?;
            let tracks = count.parse()?;
            let (cache_hits, added) = hits.take().ok_or("Missing cache hit counts")?;
            if tracks == 0 || tracks != added || cache_hits > tracks {
                return Err("Empty or inconsistent import counts".into());
            }
            // Old traces only have 10 ms timestamps. Use the native timer when present.
            let elapsed_us = total_us.take().unwrap_or(u64::from(elapsed_ms) * 1000);
            trace.imports.push(Import {
                start_ms,
                elapsed_us,
                apple_tracks: apple_tracks.take(),
                tracks,
                cache_hits,
                metrics: std::mem::take(&mut metrics),
            });
        } else if matches!(
            body,
            "20 UI: DISPLAY_LAYOUT #1" | "20 UI: DISPLAY_LAYOUT # 1"
        ) {
            trace.first_layout_ms.get_or_insert(ms);
        } else if let Some(value) = body.strip_prefix("LIB: PLAYLISTS US ") {
            if let Some(import) = trace.imports.last_mut() {
                import.metrics.insert("playlists_us", value.parse()?);
            }
        } else if started.is_some() {
            if body == "CAT: SCAN INCOMPLETE" {
                return Err("Incomplete library scan; timings are not comparable".into());
            } else if let Some(value) = body.strip_prefix("CAT: CACHE HITS ") {
                hits = Some(pair(value)?);
            } else if let Some(value) = body.strip_prefix("CAT: TOTAL US ") {
                total_us = Some(u64::from(value.parse::<u32>()?));
            } else if let Some(value) = body.strip_prefix("CAT: FAT HINT HITS ") {
                metrics.insert("fat_hits", value.parse()?);
            } else if let Some((label, values)) = body.rsplit_once(' ') {
                if let Some(&(_, first, second)) = PAIRS.iter().find(|p| p.0 == label) {
                    let (a, b) = pair(values)?;
                    if second == "partial_mask" && b != 0 {
                        return Err(format!("Partial library import (mask {b:#x})").into());
                    }
                    metrics.insert(first, a);
                    metrics.insert(second, b);
                }
            }
        }
    }
    if started.is_some() || trace.imports.is_empty() {
        return Err("Missing or unfinished shared library import in boot log".into());
    }
    Ok(trace)
}

#[derive(Deserialize)]
struct BootReport {
    boot: Menu,
    hz: u32,
}

#[derive(Deserialize)]
struct Menu {
    main_menu: u32,
}

fn menu_us(ticks: u32, hz: u32) -> CliResult<Option<u64>> {
    if hz == 0 {
        return Err("Missing device clock frequency".into());
    }
    Ok((ticks != 0).then(|| u64::from(ticks) * 1_000_000 / u64::from(hz)))
}

#[derive(Debug, Serialize)]
struct Comparison {
    elapsed_us: i64,
    metrics: BTreeMap<&'static str, i64>,
}

fn compare(candidate: &Trace, baseline: &Trace) -> CliResult<Vec<Comparison>> {
    if candidate.imports.len() < baseline.imports.len() {
        return Err("Candidate is missing a baseline library reload".into());
    }
    candidate
        .imports
        .iter()
        .zip(&baseline.imports)
        .enumerate()
        .map(|(i, (new, old))| {
            if (new.tracks, new.apple_tracks, new.cache_hits)
                != (old.tracks, old.apple_tracks, old.cache_hits)
            {
                return Err(format!(
                    "Import {}: track or cache hit counts differ from baseline",
                    i + 1
                )
                .into());
            }
            let metrics = new
                .metrics
                .iter()
                .filter_map(|(&key, &value)| {
                    old.metrics
                        .get(key)
                        .map(|&base| (key, i64::from(value) - i64::from(base)))
                })
                .collect();
            Ok(Comparison {
                elapsed_us: new.elapsed_us as i64 - old.elapsed_us as i64,
                metrics,
            })
        })
        .collect()
}

impl Options {
    pub(super) fn saved(&self, path: &str, json: bool) -> CliResult<u8> {
        let menu = if let Some(path) = &self.boot_json {
            let report: BootReport = serde_json::from_slice(&read_bounded(path, LOG_LIMIT)?)?;
            menu_us(report.boot.main_menu, report.hz)?
        } else {
            None
        };
        self.report(parse_log(&read_bounded(path, LOG_LIMIT)?)?, menu, json)
    }

    pub(super) fn live(&self, debugger: &mut Debugger, json: bool) -> CliResult<u8> {
        let trace = parse_log(&debugger.boot_log()?)?;
        let menu = menu_us(debugger.boot_times()?.main_menu, debugger.info().clock_hz)?;
        self.report(trace, menu, json)
    }

    fn meets_budget(&self, trace: &Trace, menu: Option<u64>) -> bool {
        self.budget_ms.is_none_or(|limit| {
            trace
                .imports
                .iter()
                .all(|i| i.elapsed_us < u64::from(limit) * 1000)
        }) && self
            .menu_budget_ms
            .is_none_or(|limit| menu.is_some_and(|us| us < u64::from(limit) * 1000))
    }

    fn report(&self, trace: Trace, menu: Option<u64>, json: bool) -> CliResult<u8> {
        let deltas = match &self.baseline {
            Some(path) => compare(&trace, &parse_log(&read_bounded(path, LOG_LIMIT)?)?)?,
            None => Vec::new(),
        };
        let passed = self.meets_budget(&trace, menu);
        if json {
            print_json(&serde_json::json!({
                "imports": trace.imports, "first_layout_ms": trace.first_layout_ms,
                "main_menu_us": menu, "delta_from_baseline": deltas,
                "budget_ms": self.budget_ms, "menu_budget_ms": self.menu_budget_ms,
                "within_budget": passed,
            }))?;
        } else {
            let mut out = io::stdout().lock();
            for (index, import) in trace.imports.iter().enumerate() {
                write!(
                    out,
                    "Import {}: {:.3} s, {}/{} cache hits",
                    index + 1,
                    import.elapsed_us as f64 / 1e6,
                    import.cache_hits,
                    import.tracks
                )?;
                if let Some(delta) = deltas.get(index) {
                    write!(
                        out,
                        " ({:+.3} s vs baseline)",
                        delta.elapsed_us as f64 / 1e6
                    )?;
                }
                writeln!(out)?;
                for (name, value) in &import.metrics {
                    write!(out, "  {name}: {value}")?;
                    if let Some(delta) = deltas.get(index).and_then(|d| d.metrics.get(name)) {
                        write!(out, " ({delta:+})")?;
                    }
                    writeln!(out)?;
                }
            }
            if let Some(ms) = trace.first_layout_ms {
                writeln!(out, "First layout: {ms} ms")?;
            }
            if let Some(us) = menu {
                writeln!(out, "Main menu: {:.3} s", us as f64 / 1e6)?;
            } else if self.menu_budget_ms.is_some() {
                writeln!(out, "Main menu: not recorded")?;
            }
            if !passed {
                writeln!(out, "Timing budget not met")?;
            }
        }
        Ok(if passed { 0 } else { 2 })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const OLD: &str = "[18.17] 11 LIB: APPLE TRACKS 0\n[18.17] 12 CAT: IMPORT START\n[77.35] CAT: CACHE HITS 8160/8160\n[77.36] 17 CAT: IMPORT DONE CNT 8160\n[99.81] 20 UI: DISPLAY_LAYOUT # 1\n";
    const NEW: &str = "[20.22] 11 LIB: APPLE TRACKS 0\n[20.22] 12 CAT: IMPORT START\n[45.00] TREE: FAT MISS COUNT US 42/334\n[45.01] CAT: CACHE HITS 8160/8160\n[45.02] CAT: NATIVE SAVE US 2812/324\n[45.02] CAT: TOTAL US 24799876\n[45.03] 17 CAT: IMPORT DONE CNT 8160\n[45.04] LIB: PLAYLISTS US 7401\n";

    #[test]
    fn old_timestamps_and_precise_new_counters_compare_across_reloads() {
        let baseline = parse_log(OLD.as_bytes()).unwrap();
        let boot = "[0.01] RenewOS: CORE START\n[0.02] SYSTEM START:renewos\n[0.03] SYSTEM OK:renewos\n[0.04] RenewOS: CORE READY\n";
        let new = parse_log(format!("{boot}{NEW}{OLD}").as_bytes()).unwrap();
        assert_eq!(new.first_layout_ms, Some(99810));
        let current = parse_log(OLD.replace("# 1", "#1").as_bytes()).unwrap();
        assert_eq!(current.first_layout_ms, baseline.first_layout_ms);
        assert_eq!(new.imports[1].elapsed_us, 59_190_000);
        assert!(new.imports[1].metrics.is_empty());
        assert_eq!(new.imports[0].metrics["fat_misses"], 42);
        assert_eq!(new.imports[0].metrics["native_us"], 2812);
        assert_eq!(new.imports[0].metrics["playlists_us"], 7401);
        assert_eq!(compare(&new, &baseline).unwrap()[0].elapsed_us, -34_390_124);
        assert!(compare(&baseline, &new).is_err());
        let cold = parse_log(OLD.replace("8160/", "0/").as_bytes()).unwrap();
        assert!(compare(&cold, &baseline).is_err());
    }

    #[test]
    fn incomplete_imports_are_not_benchmark_results() {
        for log in [
            OLD.replace("8160/8160", "9000/8160"),
            OLD.replace("CNT 8160", "CNT 8159"),
            OLD.replace("77.36", "00.00"),
            OLD.replace(
                "CAT: CACHE HITS",
                "CAT: SCAN INCOMPLETE\n[77.35] CAT: CACHE HITS",
            ),
            NEW.replace("NATIVE SAVE US 2812/324", "DUP PARTIAL 0/32"),
            NEW.replace("TOTAL US 24799876", "TOTAL US ?"),
            format!("{NEW}[91.01] 12 CAT: IMPORT START\n"),
        ] {
            assert!(parse_log(log.as_bytes()).is_err(), "{log}");
        }
    }

    #[test]
    fn budgets_cover_every_reload_and_never_use_first_layout_as_main_menu() {
        let opts = Options {
            log: None,
            baseline: None,
            boot_json: None,
            budget_ms: Some(30_000),
            menu_budget_ms: Some(70_000),
        };
        let fast = parse_log(NEW.as_bytes()).unwrap();
        let reload = parse_log(format!("{NEW}{OLD}").as_bytes()).unwrap();
        assert!(opts.meets_budget(&fast, menu_us(69999, 1000).unwrap()));
        assert!(!opts.meets_budget(&fast, menu_us(70000, 1000).unwrap()));
        assert!(!opts.meets_budget(&fast, menu_us(0, 1000).unwrap()));
        assert!(!opts.meets_budget(&reload, Some(69_000_000)));
        let boundary = parse_log(NEW.replace("24799876", "30000000").as_bytes()).unwrap();
        assert!(!opts.meets_budget(&boundary, Some(69_000_000)));
    }
}
