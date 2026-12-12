//! Wizard navigation and progress independent of the window system.
//! doc: docs/dev/reference/setup-program.md#state-machine
use crate::{
    engine::{Failure, Update},
    protocol::{Event, License},
};
use std::{
    collections::{BTreeMap, BTreeSet, VecDeque},
    path::PathBuf,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Page {
    Welcome,
    Copy,
    Location,
    Engines,
    Progress,
    Confirm,
    Done,
    Failed,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Work {
    Welcome,
    Copy,
    Location,
    Install,
}

pub struct Model {
    pub page: Page,
    pub work: Option<Work>,
    pub checked: bool,
    pub repair: bool,
    pub seconds: f64,
    pub space: Option<(u64, u64)>,
    pub offers: BTreeMap<String, License>,
    pub accepted: BTreeSet<String>,
    pub overall: f64,
    pub step: String,
    pub counts: Option<(u64, u64)>,
    pub elapsed: u64,
    pub remaining: Option<u64>,
    rates: VecDeque<f64>,
    sample: (u64, f64),
    pub stalled: bool,
    pub warnings: Vec<(String, String)>,
    pub details: VecDeque<String>,
    pub log: PathBuf,
    pub issue: Option<String>,
    pub retry_step: Option<String>,
    pub retry_work: Work,
}
impl Default for Model {
    fn default() -> Self {
        Self {
            page: Page::Welcome,
            work: None,
            checked: false,
            repair: false,
            seconds: 0.,
            space: None,
            offers: BTreeMap::new(),
            accepted: BTreeSet::new(),
            overall: 0.,
            step: String::new(),
            counts: None,
            elapsed: 0,
            remaining: None,
            rates: VecDeque::new(),
            sample: (0, 0.),
            stalled: false,
            warnings: vec![],
            details: VecDeque::new(),
            log: PathBuf::new(),
            issue: None,
            retry_step: None,
            retry_work: Work::Welcome,
        }
    }
}
impl Model {
    pub fn begin(&mut self, work: Work) {
        self.work = Some(work);
        self.retry_work = work;
        self.checked = false;
        self.issue = None;
        self.stalled = false;
        self.log.clear();
        self.details.clear();
        if work == Work::Welcome {
            self.offers.clear();
            self.accepted.clear();
        }
        if work == Work::Install {
            self.page = Page::Progress;
            self.overall = 0.;
            self.step.clear();
            self.counts = None;
            self.sample = (0, 0.);
            self.elapsed = 0;
            self.remaining = None;
            self.rates.clear();
            self.warnings.clear();
        }
    }
    pub fn advance(&mut self) -> Option<Work> {
        if self.work.is_some() {
            return None;
        }
        match self.page {
            Page::Welcome if self.checked => {
                self.page = Page::Copy;
                self.checked = false;
            }
            Page::Copy if self.checked => {
                self.page = Page::Location;
                return Some(Work::Location);
            }
            Page::Location if self.checked && !self.offers.is_empty() => self.page = Page::Engines,
            Page::Location if self.checked => return Some(Work::Install),
            Page::Engines => return Some(Work::Install),
            Page::Failed => return Some(self.retry_work),
            _ => (),
        }
        None
    }
    pub fn back(&mut self) -> Option<Work> {
        if self.work.is_some() {
            return None;
        }
        match self.page {
            Page::Copy => {
                self.page = Page::Welcome;
                return Some(Work::Welcome);
            }
            Page::Location => {
                self.page = Page::Copy;
                return Some(Work::Copy);
            }
            Page::Engines => {
                self.page = Page::Location;
                return Some(Work::Location);
            }
            _ => (),
        }
        None
    }
    pub fn toggle(&mut self, id: &str) {
        if self.page == Page::Engines && self.offers.contains_key(id) && !self.accepted.remove(id) {
            self.accepted.insert(id.into());
        }
    }
    pub fn confirm(&mut self) {
        if self.page == Page::Progress {
            self.page = Page::Confirm;
        }
    }
    pub fn resume(&mut self) {
        if self.page == Page::Confirm {
            self.page = Page::Progress;
        }
    }
    pub fn detail(&mut self, s: String) {
        if self.details.len() == 16 {
            self.details.pop_front();
        }
        self.details.push_back(s);
    }
    fn progress(&mut self, overall: f64) {
        self.overall = self.overall.max(overall.clamp(0., 1.));
        let dt = self.elapsed.saturating_sub(self.sample.0);
        if dt < 3 {
            return;
        }
        let rate = (self.overall - self.sample.1) / dt as f64;
        self.sample = (self.elapsed, self.overall);
        self.rates.push_back(rate);
        if self.rates.len() > 3 {
            self.rates.pop_front();
        }
        let min = self.rates.iter().copied().fold(f64::INFINITY, f64::min);
        let max = self.rates.iter().copied().fold(0., f64::max);
        self.remaining = (self.rates.len() == 3 && min > 0. && max <= min * 1.25)
            .then(|| ((1. - self.overall) / (self.rates.iter().sum::<f64>() / 3.)).round() as u64);
    }
    pub fn update(&mut self, u: Update) {
        match u {
            Update::Log(p) => self.log = p,
            Update::Detail(s) => self.detail(s),
            Update::Stalled(b) => {
                self.stalled = b;
                if b {
                    self.remaining = None;
                }
            }
            Update::Event(ev) => match ev {
                Event::Start { log } => self.log = log.into(),
                Event::Plan { weight, .. } => self.seconds = weight,
                Event::Space { needed, free } => self.space = Some((needed, free)),
                Event::License(l) if self.work == Some(Work::Welcome) => {
                    self.offers.insert(l.engine.clone(), l);
                }
                Event::License(_) => self.warnings.push(("vendor-license".into(), String::new())),
                Event::Warning { code, fields } => {
                    let subject = fields["engine"]
                        .as_str()
                        .map(str::to_uppercase)
                        .or_else(|| fields["file"].as_str().map(str::to_owned))
                        .unwrap_or_default();
                    self.warnings.push((code, subject));
                }
                Event::Error { code, step, text, log } => {
                    self.issue = Some(code);
                    if !log.is_empty() {
                        self.log = log.into();
                    }
                    if self.work == Some(Work::Install) {
                        self.retry_step = (!matches!(step.as_str(), "" | "runner")).then_some(step);
                    }
                    self.detail(text);
                }
                Event::Progress { step, overall, done, total, .. } => {
                    self.step = step;
                    self.counts = done.zip(total);
                    self.progress(overall);
                }
                Event::Step { step, state } if state == "start" => {
                    self.step = step;
                    self.counts = None;
                }
                _ => (),
            },
        }
    }
    pub fn finish(&mut self, result: Result<i32, Failure>) {
        let Some(work) = self.work.take() else { return };
        let code = match result {
            Ok(code) => code,
            Err(e) => {
                self.issue = Some(e.key);
                self.detail(e.detail);
                e.exit
            }
        };
        self.checked = code == 0;
        self.stalled = false;
        if self.checked {
            self.page = match work {
                Work::Welcome => Page::Welcome,
                Work::Copy => Page::Copy,
                Work::Location => Page::Location,
                Work::Install => Page::Done,
            };
            if work == Work::Install {
                self.overall = 1.;
                self.retry_step = None;
            }
        } else {
            self.issue.get_or_insert_with(|| if code == 124 { "cancelled" } else { "check-log" }.into());
            self.page = match work {
                Work::Copy => Page::Copy,
                Work::Location => Page::Location,
                _ => Page::Failed,
            };
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn ok(m: &mut Model, w: Work) {
        m.begin(w);
        m.finish(Ok(0));
    }
    #[test]
    fn previews_gate_navigation_and_installation() {
        let mut m = Model::default();
        assert_eq!(m.advance(), None);
        ok(&mut m, Work::Welcome);
        m.advance();
        assert_eq!(m.page, Page::Copy);
        m.begin(Work::Copy);
        m.finish(Ok(122));
        m.advance();
        assert_eq!(m.page, Page::Copy);
        ok(&mut m, Work::Copy);
        assert_eq!(m.advance(), Some(Work::Location));
        ok(&mut m, Work::Location);
        assert_eq!(m.advance(), Some(Work::Install));
        m.begin(Work::Install);
        m.confirm();
        assert_eq!(m.page, Page::Confirm);
        m.resume();
        m.confirm();
        m.finish(Ok(124));
        assert_eq!(m.page, Page::Failed);
        assert_eq!(m.issue.as_deref(), Some("cancelled"));
        assert_eq!(m.advance(), Some(Work::Install));
        ok(&mut m, Work::Install);
        assert_eq!(m.page, Page::Done);
    }
    #[test]
    fn refusing_location_keeps_the_path_editable_and_offers_start_unchecked() {
        let mut m = Model::default();
        m.begin(Work::Location);
        m.finish(Err(Failure::new("disk-space", "", 121)));
        assert_eq!(m.page, Page::Location);
        m.advance();
        assert_eq!(m.page, Page::Location);
        m.begin(Work::Welcome);
        m.update(Update::Event(Event::License(License {
            engine: "fsr".into(),
            vendor: "amd".into(),
            license: "license".into(),
            license_url: "https://example.org".into(),
            files: vec![],
            total_bytes: 42,
            commit: String::new(),
            license_sha256: String::new(),
        })));
        ok(&mut m, Work::Location);
        m.advance();
        assert_eq!(m.page, Page::Engines);
        assert!(m.accepted.is_empty());
        m.toggle("unknown");
        m.toggle("fsr");
        assert_eq!(m.accepted.len(), 1);
        m.toggle("fsr");
        assert!(m.accepted.is_empty());
        assert_eq!(m.back(), Some(Work::Location));
    }
    #[test]
    fn estimate_requires_consistent_progress_and_retry_keeps_the_failed_step() {
        let mut m = Model::default();
        m.begin(Work::Install);
        for i in 1..=3 {
            m.elapsed = i * 3;
            m.progress(i as f64 * 0.1);
            assert_eq!(m.remaining.is_some(), i == 3);
        }
        m.elapsed = 12;
        m.progress(0.1);
        assert!(m.remaining.is_none() && m.overall > 0.29);
        m.update(Update::Event(Event::Error {
            code: "translate-failed".into(),
            step: "shader-translate".into(),
            text: "detail".into(),
            log: "logs/setup.log".into(),
        }));
        m.finish(Ok(121));
        assert_eq!(m.retry_step.as_deref(), Some("shader-translate"));
        assert_eq!(m.advance(), Some(Work::Install));
    }
}
