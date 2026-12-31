//! Wizard navigation and progress independent of the window system.
//! doc: docs/dev/reference/setup-program.md#state-machine
use crate::{
    engine::{Failure, Update},
    protocol::{Event, License},
    shortcuts::Places,
};
use std::{
    collections::{BTreeMap, BTreeSet, VecDeque},
    path::PathBuf,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Page {
    Prepare,
    Engines,
    Progress,
    Confirm,
    Done,
    Failed,
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Work {
    Welcome,
    Search,
    Copy,
    Location,
    Install,
}

/// What the runner said of a path the player chose.
#[derive(Debug, Default, Clone)]
pub struct Check {
    pub ok: bool,
    pub issue: Option<String>,
}

pub struct Model {
    pub page: Page,
    pub work: Option<Work>,
    /// The runner answered: this package can install.
    pub usable: bool,
    pub copy: Check,
    pub location: Check,
    /// The copy came from the search, not from the player.
    pub found: bool,
    pub shortcuts: Places,
    /// The box of the firewall rule, never ticked by itself; none where the system has no such rule.
    pub firewall: Option<bool>,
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
            page: Page::Prepare,
            work: None,
            usable: false,
            copy: Check::default(),
            location: Check::default(),
            found: false,
            shortcuts: Places { desktop: true, menu: true },
            firewall: cfg!(windows).then_some(false),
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
        self.issue = None;
        self.stalled = false;
        self.log.clear();
        self.details.clear();
        match work {
            Work::Copy => self.copy = Check::default(),
            Work::Location => self.location = Check::default(),
            _ => (),
        }
        if work == Work::Welcome {
            self.usable = false;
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
            Page::Prepare if self.ready() && !self.offers.is_empty() => self.page = Page::Engines,
            Page::Prepare if self.ready() => return Some(Work::Install),
            Page::Engines => return Some(Work::Install),
            Page::Failed => return Some(self.retry_work),
            _ => (),
        }
        None
    }
    pub fn back(&mut self) {
        if self.work.is_none() && self.page == Page::Engines {
            self.page = Page::Prepare;
        }
    }
    /// The copy and the folder both passed the runner's checks.
    pub fn ready(&self) -> bool {
        self.work.is_none() && self.usable && self.copy.ok && self.location.ok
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
        let ok = code == 0;
        self.stalled = false;
        if !ok {
            self.issue.get_or_insert_with(|| if code == 124 { "cancelled" } else { "check-log" }.into());
        }
        match work {
            // a path the player can correct: its refusal is told beside it
            Work::Copy => self.copy = Check { ok, issue: self.issue.take() },
            Work::Location => self.location = Check { ok, issue: self.issue.take() },
            Work::Search => (),
            Work::Welcome if ok => {
                self.usable = true;
                self.page = Page::Prepare;
            }
            Work::Install if ok => {
                self.page = Page::Done;
                self.overall = 1.;
                self.retry_step = None;
            }
            _ => self.page = Page::Failed,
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
    fn both_checks_gate_the_installation() {
        let mut m = Model::default();
        assert_eq!(m.advance(), None);
        ok(&mut m, Work::Welcome);
        m.begin(Work::Copy);
        m.finish(Ok(122));
        ok(&mut m, Work::Location);
        assert_eq!((m.advance(), m.page), (None, Page::Prepare));
        assert!(m.copy.issue.is_some() && m.location.ok);
        ok(&mut m, Work::Copy);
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
    fn a_refused_folder_is_told_beside_it_and_offers_start_unchecked() {
        let mut m = Model::default();
        ok(&mut m, Work::Welcome);
        ok(&mut m, Work::Copy);
        m.begin(Work::Location);
        m.finish(Err(Failure::new("disk-space", "", 121)));
        assert_eq!((m.location.issue.as_deref(), &m.issue), (Some("disk-space"), &None));
        m.advance();
        assert_eq!(m.page, Page::Prepare);
        m.offers.insert(
            "fsr".into(),
            License {
                engine: "fsr".into(),
                vendor: "amd".into(),
                license: "license".into(),
                license_url: "https://example.org".into(),
                files: vec![],
                total_bytes: 42,
                commit: String::new(),
                license_sha256: String::new(),
            },
        );
        ok(&mut m, Work::Location);
        m.advance();
        assert_eq!(m.page, Page::Engines);
        assert!(m.accepted.is_empty());
        m.toggle("unknown");
        m.toggle("fsr");
        assert_eq!(m.accepted.len(), 1);
        m.toggle("fsr");
        assert!(m.accepted.is_empty());
        m.back();
        assert_eq!(m.page, Page::Prepare);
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
