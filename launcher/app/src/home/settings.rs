//! The settings pages: every row the table gives the page, drawn by its kind.
//! doc: docs/dev/reference/launcher.md#the-settings

use egui::{Align, Color32, Layout, Mesh, Rect, Sense, Stroke, Ui, UiBuilder, pos2, vec2};
use mtf_launcher_core::home::Home;
use mtf_launcher_core::settings::{Kind, Label, Page, Row};
use mtf_ui::appearance::*;
use mtf_ui::controls::{self, ButtonStyle, Range, button, card, label, wrapped};

use super::screen::{Action, not_saved};

/// Pages whose remaining rows only the running game can offer.
const MORE_IN_GAME: [&str; 2] = ["controls", "game"];
const CONTROL_WIDTH: f32 = 320.;

pub const ROWS_MARGIN: egui::Margin = egui::Margin::symmetric(20, 4);

/// What a row says at its left.
#[derive(Clone, Copy)]
pub enum Words {
    /// This text alone.
    Name(&'static str),
    /// The setting's name and what it does.
    Help,
}

pub fn page(ui: &mut Ui, page: &'static Page, home: &Home, to_model: bool) -> Option<Action> {
    let mut act = None;
    let area = ui.max_rect();
    label(ui, &home.texts.get(page.label), 30., TEXT);
    if home.locked() {
        label(ui, &home.text("locked"), 14.5, AMBER);
    } else if let Some(why) = &home.not_saved {
        label(ui, &not_saved(home, why), 14.5, ERROR);
    }
    ui.add_space(8.);
    let foot = Rect::from_min_max(pos2(area.left(), area.bottom() - 40.), area.max);
    let content = Rect::from_min_max(ui.cursor().min, pos2(area.right(), foot.top() - 14.));
    let mut body = ui.new_child(UiBuilder::new().max_rect(content).id_salt("rows"));
    let scrolled = egui::ScrollArea::vertical().auto_shrink([false, false]).show(&mut body, |ui| {
        ui.spacing_mut().item_spacing.y = 8.;
        if !page.notice.is_empty() {
            label(ui, &home.texts.get(page.notice), 14.5, DIM);
        }
        for section in page.sections {
            let rows: Vec<_> = home.rows(page.id, section.id).collect();
            if rows.is_empty() {
                continue;
            }
            heading(ui, &home.texts.get(section.label));
            card().inner_margin(ROWS_MARGIN).show(ui, |ui| {
                ui.set_width(ui.available_width());
                ui.spacing_mut().item_spacing.y = 0.;
                for (i, row) in rows.into_iter().enumerate() {
                    setting(ui, row, home, Words::Help, i == 0, &mut act);
                }
            });
            ui.add_space(10.);
            if (page.id, section.id) == ("graphics", "aa") && home.takes_model() {
                if to_model {
                    ui.scroll_to_cursor_animation(Some(Align::TOP), egui::style::ScrollAnimation::none());
                    ui.ctx().request_discard("the scroll shows in the next pass");
                }
                model(ui, home, &mut act);
            }
        }
        if page.id == "graphics" && !home.facts.known {
            label(ui, &home.text("first-run"), 14., DIM);
        }
        if MORE_IN_GAME.contains(&page.id) {
            label(ui, &home.text("in-game"), 14., DIM);
        }
    });
    if scrolled.state.clamped_offset().y + scrolled.inner_rect.height() < scrolled.content_size.y - 1. {
        fade(ui, scrolled.inner_rect);
    }
    let mut foot =
        ui.new_child(UiBuilder::new().max_rect(foot).id_salt("foot").layout(Layout::left_to_right(Align::Center)));
    let can_restore = !home.locked() && home.page_changed(page.id);
    if button(&mut foot, &home.text("restore"), ButtonStyle::Secondary, can_restore).clicked() {
        act = Some(Action::Restore(page.id));
    }
    act
}

/// DLSS 5's file, which only the player can bring: whether it is in its place, and the button that puts it there.
fn model(ui: &mut Ui, home: &Home, act: &mut Option<Action>) {
    heading(ui, "DLSS 5");
    card().inner_margin(egui::Margin::symmetric(20, 14)).show(ui, |ui| {
        ui.set_width(ui.available_width());
        let (says, does, style) = if home.model {
            ("dlss5-there", "dlss5-replace", ButtonStyle::Secondary)
        } else {
            ("dlss5-help", "dlss5-add", ButtonStyle::Primary)
        };
        label(ui, &home.text(says), 14.5, TEXT);
        if let Some(note) = &home.model_note {
            label(ui, &note.text, 14.5, if note.done { BALL } else { ERROR });
        }
        if button(ui, &home.text(does), style, !home.locked()).clicked() {
            *act = Some(Action::AddModel);
        }
    });
    ui.add_space(10.);
}

/// A group's name, above its card.
pub fn heading(ui: &mut Ui, name: &str) {
    label(ui, name, 15., DIM);
}

/// More rows below: the last ones seen fade out.
pub fn fade(ui: &Ui, area: Rect) {
    let rect = Rect::from_min_max(pos2(area.left(), area.bottom() - 36.), area.max);
    let mut mesh = Mesh::default();
    for (at, color) in [
        (rect.left_top(), Color32::TRANSPARENT),
        (rect.right_top(), Color32::TRANSPARENT),
        (rect.right_bottom(), INK),
        (rect.left_bottom(), INK),
    ] {
        mesh.colored_vertex(at, color);
    }
    mesh.add_triangle(0, 1, 2);
    mesh.add_triangle(0, 2, 3);
    ui.painter().add(mesh);
}

/// One setting (`first` of its card or not): its words at the left, its control at the right.
pub fn setting(ui: &mut Ui, row: &'static Row, home: &Home, says: Words, first: bool, act: &mut Option<Action>) {
    let width = ui.available_width();
    let words = width - CONTROL_WIDTH - 24.;
    let (name, help) = match says {
        Words::Name(key) => (home.texts.get(key), None),
        Words::Help => (home.texts.get(row.label), Some(home.texts.get(row.help))),
    };
    let title = wrapped(ui, &name, 16., words);
    let about = help.map(|h| wrapped(ui, &h, 13.5, words));
    let height = title.size().y + about.as_ref().map_or(0., |a| a.size().y + 3.);
    // a value of two lines makes its row taller
    let value = value_text(row, home).map_or(40., |v| {
        wrapped(ui, &v, controls::SELECT_SIZE, CONTROL_WIDTH - controls::SELECT_PADDING).size().y + 16.
    });
    let (rect, _) = ui.allocate_exact_size(vec2(width, height.max(value).max(40.) + 18.), Sense::hover());
    let p = ui.painter();
    if !first {
        p.hline(rect.x_range(), rect.top(), Stroke::new(1., RULE.gamma_multiply(0.6)));
    }
    let top = rect.center().y - height / 2.;
    let below = top + title.size().y + 3.;
    if home.settings.changed(row) {
        p.circle_filled(pos2(rect.left() - 9., top + title.size().y / 2.), 2.5, BALL);
    }
    p.galley_with_override_text_color(pos2(rect.left(), top), title, TEXT);
    if let Some(about) = about {
        p.galley_with_override_text_color(pos2(rect.left(), below), about, DIM);
    }
    let right = Rect::from_min_max(pos2(rect.right() - CONTROL_WIDTH, rect.top()), rect.max);
    let layout = Layout::right_to_left(Align::Center);
    let mut ui = ui.new_child(UiBuilder::new().max_rect(right).id_salt(row.key).layout(layout));
    if let Some(value) = control(&mut ui, row, home, &name) {
        *act = Some(Action::Choose(row.key, value));
    }
}

fn words_of(label: &Label, home: &Home) -> String {
    match label {
        Label::Key(key) => home.texts.get(key),
        Label::Text(text) => text.clone(),
    }
}

/// The words of a choice row's value now.
fn value_text(row: &Row, home: &Home) -> Option<String> {
    let now = home.settings.shown(row, &home.facts);
    let offered = (row.kind == Kind::Choice).then(|| home.settings.offered(row, &home.facts))?;
    offered.iter().find(|(v, _)| v == now).map(|(_, l)| words_of(l, home))
}

fn control(ui: &mut Ui, row: &'static Row, home: &Home, name: &str) -> Option<String> {
    let enabled = !home.locked();
    let now = home.settings.shown(row, &home.facts);
    match row.kind {
        Kind::Toggle => {
            let on = now != "0";
            controls::toggle(ui, on, name, enabled).clicked().then(|| if on { "0".into() } else { "1".into() })
        }
        Kind::Slider { lo, hi, step, unit } => {
            let unit = if unit.is_empty() { String::new() } else { home.texts.get(unit) };
            let value = now.parse().unwrap_or(lo);
            controls::slider(ui, value, Range { lo, hi, step }, &unit, name, enabled).map(|v| v.to_string())
        }
        Kind::Choice => {
            let offered = home.settings.offered(row, &home.facts);
            let current = offered.iter().position(|(v, _)| v == now).unwrap_or(0);
            let names: Vec<_> = offered.iter().map(|(_, l)| words_of(l, home)).collect();
            controls::select(ui, row.key, current, &names, enabled).and_then(|i| offered.get(i)).map(|(v, _)| v.clone())
        }
    }
}
