//! The window's layout: the pages at the left, one at a time at the right. Both the window and the pictures call
//! `Screen::draw`; it changes nothing but its own page and returns what the player asked.
//! doc: docs/dev/reference/launcher.md#the-window

use std::path::PathBuf;

use egui::{Align, Color32, Layout, Rect, Response, Sense, Shape, Stroke, StrokeKind, Ui, UiBuilder, pos2, vec2};
use mtf_launcher_core::home::{Home, QUICK, State};
use mtf_launcher_core::rows::PAGES;
use mtf_launcher_core::settings::Page;
use mtf_launcher_core::{settings, texts};
use mtf_ui::appearance::*;
use mtf_ui::controls::{ButtonStyle, button, card, label, select_id, wrapped};

use super::mods;
use super::settings::{self as rows, Words, setting};

/// The court behind the first page: its floor and its lines.
pub const COURT: Color32 = Color32::from_rgb(24, 40, 48);
pub const COURT_LINE: Color32 = Color32::from_rgb(66, 92, 104);

#[derive(Debug)]
pub enum Action {
    Play,
    Show,
    CloseGame,
    EndGame,
    Choose(&'static str, String),
    Restore(&'static str),
    Dismiss,
    Copy(String),
    Open(PathBuf),
    Setup,
    Import,
    DismissImport,
    AddToSteam,
    LookAtMods,
    TurnMod(String, bool),
    AddMod,
    AddModel,
}

pub struct Screen {
    /// The settings page shown, or None for the first page.
    pub page: Option<&'static Page>,
    /// The mods page is shown instead.
    pub mods: bool,
    /// The setup program is here to be offered.
    setup: bool,
    /// The platform can show the game's window and close it.
    reaches: bool,
    focused: bool,
    /// The setting whose list the next drawing opens (the pictures).
    pub open: Option<&'static str>,
    /// The settings page stays scrolled to DLSS 5's card (the pictures).
    pub to_model: bool,
}

impl Screen {
    pub fn new(setup: bool, reaches: bool) -> Screen {
        Screen { page: None, mods: false, setup, reaches, focused: false, open: None, to_model: false }
    }

    pub fn draw(&mut self, ui: &mut Ui, home: &Home, assets: &Appearance) -> Option<Action> {
        if let Some(key) = self.open.take() {
            egui::Popup::open_id(ui.ctx(), select_id(key));
        }
        let rect = ui.max_rect();
        ui.painter().rect_filled(rect, 0, INK);
        let side = Rect::from_min_size(rect.min, vec2((rect.width() * 0.22).clamp(212., 264.), rect.height()));
        let opened = self.rail(&mut ui.new_child(UiBuilder::new().max_rect(side).id_salt("rail")), home, assets);
        let pad = if rect.width() < 1080. { 24. } else { 36. };
        let main = Rect::from_min_max(pos2(side.right() + pad, rect.top() + pad), rect.max - vec2(pad, pad));
        let id = if self.mods { "mods" } else { self.page.map_or("home", |p| p.id) };
        let mut body = ui.new_child(UiBuilder::new().max_rect(main).id_salt(id));
        let act = match self.page {
            _ if self.mods => mods::page(&mut body, home),
            None => self.first_page(&mut body, home, assets),
            Some(page) => rows::page(&mut body, page, home, self.to_model),
        };
        opened.or(act)
    }

    fn rail(&mut self, ui: &mut Ui, home: &Home, assets: &Appearance) -> Option<Action> {
        ui.painter().rect_filled(ui.max_rect(), 0, RAIL);
        let inner = ui.max_rect().shrink2(vec2(14., 26.));
        let mut ui = ui.new_child(UiBuilder::new().max_rect(inner));
        ui.horizontal(|ui| {
            ui.add_space(6.);
            ui.image((assets.logo.id(), vec2(40., 40.)));
            label(ui, &home.texts.get(texts::TITLE), 18., TEXT);
        });
        ui.add_space(26.);
        ui.spacing_mut().item_spacing.y = 4.;
        if tab(&mut ui, &home.text("play"), self.page.is_none() && !self.mods).clicked() {
            (self.page, self.mods) = (None, false);
        }
        ui.add_space(8.);
        for page in PAGES {
            if tab(&mut ui, &home.texts.get(page.label), self.page.is_some_and(|p| p.id == page.id)).clicked() {
                (self.page, self.mods) = (Some(page), false);
            }
        }
        ui.add_space(8.);
        let mods = tab(&mut ui, &home.text("mods"), self.mods).clicked();
        if mods {
            (self.page, self.mods) = (None, true);
        }
        mods.then_some(Action::LookAtMods)
    }

    fn first_page(&mut self, ui: &mut Ui, home: &Home, assets: &Appearance) -> Option<Action> {
        let mut act = None;
        let area = ui.max_rect();
        let foot = Rect::from_min_max(pos2(area.left(), area.bottom() - 40.), area.max);
        let content = Rect::from_min_max(area.min, pos2(area.right(), foot.top() - 14.));
        let mut body = ui.new_child(UiBuilder::new().max_rect(content).id_salt("first"));
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(&mut body, |ui| {
            ui.spacing_mut().item_spacing.y = 14.;
            self.hero(ui, home, assets, &mut act);
            notice(ui, home, &mut act);
            import_note(ui, home, &mut act);
            if home.state != State::Blocked {
                quick(ui, home, &mut act);
            }
        });
        let mut foot =
            ui.new_child(UiBuilder::new().max_rect(foot).id_salt("foot").layout(Layout::left_to_right(Align::Center)));
        for (name, folder) in
            [("saves", &home.folders.saves), ("logs", &home.folders.logs), ("folder", &home.inst.root)]
        {
            if button(&mut foot, &home.text(name), ButtonStyle::Secondary, true).clicked() {
                act = Some(Action::Open(folder.clone()));
            }
        }
        // a running game would write its own save over it
        if button(&mut foot, &home.text("import"), ButtonStyle::Secondary, !home.locked()).clicked() {
            act = Some(Action::Import);
        }
        if home.state != State::Blocked
            && button(&mut foot, &home.text("steam"), ButtonStyle::Secondary, true).clicked()
        {
            act = Some(Action::AddToSteam);
        }
        act
    }

    /// The state of the game in large words and its one next step, over a court.
    fn hero(&mut self, ui: &mut Ui, home: &Home, assets: &Appearance, act: &mut Option<Action>) {
        let (title, help) = match home.state {
            State::Ready => (home.text("ready"), String::from("Mario Tennis Fever 1.1.1")),
            State::Blocked => (home.text("blocked"), String::from("Mario Tennis Fever 1.1.1")),
            State::Running => (home.text("running"), home.text("running-help")),
            State::Closing { .. } => (home.text("closing"), String::new()),
        };
        let (rect, _) = ui.allocate_exact_size(vec2(ui.available_width(), 236.), Sense::hover());
        court(ui, rect, assets);
        let words =
            Rect::from_min_max(rect.min + vec2(28., 26.), pos2(rect.left() + rect.width() * 0.56, rect.bottom()));
        let mut words = ui.new_child(UiBuilder::new().max_rect(words).id_salt("words"));
        label(&mut words, &title, 32., TEXT);
        words.add_space(2.);
        label(&mut words, &help, 15., DIM);
        let row = Rect::from_min_max(pos2(rect.left() + 28., rect.bottom() - 82.), rect.max - vec2(28., 26.));
        let mut row =
            ui.new_child(UiBuilder::new().max_rect(row).id_salt("next").layout(Layout::left_to_right(Align::Center)));
        match home.state {
            State::Ready => {
                let play = play_button(&mut row, &home.text("play"));
                if !self.focused {
                    play.request_focus(); // Enter plays
                    self.focused = true;
                }
                if play.clicked() {
                    *act = Some(Action::Play);
                }
            }
            State::Blocked if self.setup => {
                if button(&mut row, &home.text("install"), ButtonStyle::Primary, true).clicked() {
                    *act = Some(Action::Setup);
                }
            }
            State::Running | State::Closing { .. } if !self.reaches => (),
            State::Blocked => (),
            State::Running | State::Closing { .. } => {
                if button(&mut row, &home.text("show"), ButtonStyle::Primary, true).clicked() {
                    *act = Some(Action::Show);
                }
                if home.state == (State::Closing { late: true }) {
                    if button(&mut row, &home.text("force"), ButtonStyle::Secondary, true).clicked() {
                        *act = Some(Action::EndGame);
                    }
                } else if button(&mut row, &home.text("close"), ButtonStyle::Secondary, home.state == State::Running)
                    .clicked()
                {
                    *act = Some(Action::CloseGame);
                }
            }
        }
    }
}

/// Why the game cannot start, or how it failed, with what to do about it.
fn notice(ui: &mut Ui, home: &Home, act: &mut Option<Action>) {
    let Some(message) = &home.notice else { return };
    let frame = card().fill(Color32::from_rgb(48, 33, 31)).stroke(Stroke::new(1., ERROR.gamma_multiply(0.6)));
    frame.show(ui, |ui| {
        ui.set_width(ui.available_width());
        ui.spacing_mut().item_spacing.y = 8.;
        if home.state != State::Blocked {
            label(ui, &home.text("stopped"), 17., ERROR);
        }
        label(ui, &message.text, 14.5, TEXT);
        ui.horizontal_wrapped(|ui| {
            if button(ui, &home.text("copy"), ButtonStyle::Secondary, true).clicked() {
                *act = Some(Action::Copy(message.text.clone()));
            }
            if home.state == State::Ready && button(ui, &home.text("dismiss"), ButtonStyle::Secondary, true).clicked() {
                *act = Some(Action::Dismiss);
            }
        });
    });
}

/// What came of importing a save.
fn import_note(ui: &mut Ui, home: &Home, act: &mut Option<Action>) {
    let Some(note) = &home.import else { return };
    card().show(ui, |ui| {
        ui.set_width(ui.available_width());
        ui.spacing_mut().item_spacing.y = 8.;
        label(ui, &note.text, 14.5, if note.done { TEXT } else { ERROR });
        if button(ui, &home.text("dismiss"), ButtonStyle::Secondary, true).clicked() {
            *act = Some(Action::DismissImport);
        }
    });
}

fn quick(ui: &mut Ui, home: &Home, act: &mut Option<Action>) {
    ui.spacing_mut().item_spacing.y = 8.;
    rows::heading(ui, &home.text("quick"));
    if home.locked() {
        label(ui, &home.text("locked"), 14., AMBER);
    }
    if let Some(why) = &home.not_saved {
        label(ui, &not_saved(home, why), 14., ERROR);
    }
    card().inner_margin(rows::ROWS_MARGIN).show(ui, |ui| {
        ui.set_width(ui.available_width());
        ui.spacing_mut().item_spacing.y = 0.;
        let shown = |key| settings::row(key).filter(|r| home.settings.visible(r, &home.facts));
        for (i, (row, name)) in QUICK.iter().filter_map(|(key, name)| Some((shown(key)?, *name))).enumerate() {
            let name = if name.is_empty() { row.label } else { name };
            setting(ui, row, home, Words::Name(name), i == 0, act);
        }
    });
}

pub fn not_saved(home: &Home, why: &str) -> String {
    home.texts.fill(&format!("{}not-saved", texts::HOME_PREFIX), &[("reason", why)])
}

fn tab(ui: &mut Ui, name: &str, current: bool) -> Response {
    let galley = wrapped(ui, name, 15.5, ui.available_width() - 28.);
    let (rect, response) =
        ui.allocate_exact_size(vec2(ui.available_width(), (galley.size().y + 14.).max(40.)), Sense::click());
    let p = ui.painter();
    if current || response.hovered() {
        p.rect_filled(rect, 8, if current { PANEL } else { Color32::from_rgb(28, 34, 41) });
    }
    if current {
        p.rect_filled(Rect::from_min_size(rect.left_top() + vec2(0., 10.), vec2(3., rect.height() - 20.)), 2, BALL);
    }
    if response.has_focus() {
        p.rect_stroke(rect, 8, Stroke::new(2., AMBER), StrokeKind::Inside);
    }
    let at = pos2(rect.left() + 16., rect.center().y - galley.size().y / 2.);
    p.galley_with_override_text_color(at, galley, if current { TEXT } else { DIM });
    response.widget_info(|| egui::WidgetInfo::selected(egui::Role::Button, true, current, name));
    response
}

fn play_button(ui: &mut Ui, name: &str) -> Response {
    let galley = wrapped(ui, name, 22., 260.);
    let (rect, response) = ui.allocate_exact_size(vec2((galley.size().x + 86.).max(190.), 56.), Sense::click());
    let fill = match (response.is_pointer_button_down_on(), response.hovered()) {
        (true, _) => AMBER,
        (_, true) => Color32::from_rgb(217, 255, 108),
        _ => BALL,
    };
    let p = ui.painter();
    p.rect_filled(rect, 12, fill);
    if response.has_focus() {
        p.rect_stroke(rect.expand(3.), 15, Stroke::new(2., TEXT), StrokeKind::Inside);
    }
    let left = rect.center().x - (galley.size().x + 28.) / 2.;
    let y = rect.center().y;
    let arrow = vec![pos2(left, y - 9.), pos2(left + 16., y), pos2(left, y + 9.)];
    p.add(Shape::convex_polygon(arrow, INK, Stroke::NONE));
    p.galley_with_override_text_color(pos2(left + 28., y - galley.size().y / 2.), galley, INK);
    response.widget_info(|| egui::WidgetInfo::labeled(egui::Role::Button, true, name));
    response
}

/// One half of a court seen from behind the baseline, and the mark over it.
fn court(ui: &Ui, rect: Rect, assets: &Appearance) {
    let p = ui.painter().with_clip_rect(rect.intersect(ui.clip_rect()));
    p.rect_filled(rect, 14, COURT);
    let (near, far) = (rect.bottom() + 24., rect.top() + 46.);
    let middle = rect.right() - rect.width() * 0.2;
    // x across the court (-1 to 1) and y along it (0 the net, 1 the baseline), in perspective
    let at = |x: f32, y: f32| {
        let depth = y * y * 0.55 + y * 0.45;
        pos2(middle + x * (110. + 190. * depth), far + (near - far) * depth)
    };
    let line = Stroke::new(1.6, COURT_LINE);
    for x in [-1., -0.75, 0.75, 1.] {
        p.line_segment([at(x, 0.), at(x, 1.)], line);
    }
    p.line_segment([at(-0.75, 0.5), at(0.75, 0.5)], line);
    p.line_segment([at(0., 0.), at(0., 0.5)], line);
    p.line_segment([at(-1.12, 0.), at(1.12, 0.)], Stroke::new(3., COURT_LINE));
    let logo = Rect::from_center_size(pos2(middle, rect.center().y), vec2(96., 96.));
    p.image(assets.logo.id(), logo, Rect::from_min_max(egui::Pos2::ZERO, pos2(1., 1.)), Color32::WHITE);
}
