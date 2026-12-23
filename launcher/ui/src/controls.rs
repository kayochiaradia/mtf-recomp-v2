//! Keyboard-operable controls painted in the menu palette.
//! doc: docs/dev/reference/setup-program.md#the-window
use crate::appearance::*;
use egui::{Align2, Color32, FontId, Rect, Response, Role, Sense, Stroke, StrokeKind, Ui, WidgetInfo, pos2, vec2};

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum ButtonStyle {
    Primary,
    Secondary,
    Check(bool),
}

/// Opening brackets of Chinese and Japanese, which never end a line.
pub(crate) const OPENING: [char; 6] = ['「', '『', '【', '〈', '《', '（'];

/// `text` broken into lines of at most `width`. egui may leave an opening bracket at the end of a line; it goes to
/// the next one with the words it opens.
pub fn wrapped(ui: &Ui, text: &str, size: f32, width: f32) -> std::sync::Arc<egui::Galley> {
    let mut text = text.to_owned();
    loop {
        let galley = broken(ui, &text, size, width);
        let Some(at) = stranded(&galley) else { return galley };
        let byte = text.char_indices().nth(at).map_or(text.len(), |(byte, _)| byte);
        text.insert(byte, '\n');
    }
}

/// The place, in characters, of the first opening bracket that ends a line it does not also start.
fn stranded(galley: &egui::Galley) -> Option<usize> {
    let mut start = 0;
    for row in &galley.rows {
        let line = row.text();
        let count = line.chars().count();
        if !row.ends_with_newline
            && count > 1
            && line.ends_with(OPENING)
            && start + count < galley.text().chars().count()
        {
            return Some(start + count - 1);
        }
        start += row.char_count_including_newline().0;
    }
    None
}

fn broken(ui: &Ui, text: &str, size: f32, width: f32) -> std::sync::Arc<egui::Galley> {
    let mut job = egui::text::LayoutJob::default();
    job.wrap.max_width = width;
    let mut format = egui::TextFormat::simple(FontId::proportional(size), TEXT);
    format.line_height = Some(size * 1.3);
    job.append(text, 0., format);
    ui.painter().layout_job(job)
}
pub fn button(ui: &mut Ui, label: &str, style: ButtonStyle, enabled: bool) -> Response {
    let marker = matches!(style, ButtonStyle::Check(_));
    let padding = if marker { 54. } else { 32. };
    let max = ui.available_width().max(padding + 10.);
    let galley = wrapped(ui, label, 16., max - padding);
    let width = if marker { max } else { (galley.size().x + padding).max(88.).min(max) };
    let (rect, response) = ui.allocate_exact_size(
        vec2(width, (galley.size().y + 16.).max(40.)),
        if enabled { Sense::click() } else { Sense::hover() },
    );
    let primary = style == ButtonStyle::Primary;
    let bg = match (enabled, response.is_pointer_button_down_on(), response.hovered(), primary) {
        (false, ..) => PANEL,
        (_, true, _, true) => AMBER,
        (_, _, true, true) => Color32::from_rgb(217, 255, 108),
        (_, _, _, true) => BALL,
        (_, true, _, _) => RULE,
        (_, _, true, _) => LIT,
        _ => PANEL,
    };
    let fg = if !enabled {
        DIM
    } else if primary {
        INK
    } else {
        TEXT
    };
    let p = ui.painter();
    p.rect_filled(rect, 8, bg);
    p.rect_stroke(
        rect,
        8,
        Stroke::new(
            if response.has_focus() { 2. } else { 1. },
            if response.has_focus() {
                AMBER
            } else if primary && enabled {
                bg
            } else {
                RULE
            },
        ),
        StrokeKind::Inside,
    );
    let mut x = if marker { rect.left() + 14. } else { rect.center().x - galley.size().x / 2. };
    if let ButtonStyle::Check(checked) = style {
        let box_rect = Rect::from_center_size(pos2(x + 10., rect.center().y), vec2(20., 20.));
        p.rect_filled(box_rect, 4, if checked { BALL } else { INK });
        p.rect_stroke(box_rect, 4, Stroke::new(1.5, if checked { BALL } else { DIM }), StrokeKind::Inside);
        if checked {
            tick(p, box_rect.center(), INK);
        }
        x += 30.;
        response.widget_info(|| WidgetInfo::selected(Role::CheckBox, enabled, checked, label));
    } else {
        response.widget_info(|| WidgetInfo::labeled(Role::Button, enabled, label));
    }
    p.galley_with_override_text_color(pos2(x, rect.center().y - galley.size().y / 2.), galley, fg);
    if response.gained_focus() {
        response.scroll_to_me(None);
    }
    response
}
pub fn tick(p: &egui::Painter, center: egui::Pos2, color: Color32) {
    p.line_segment([center + vec2(-4., 0.), center + vec2(-1., 3.)], Stroke::new(1.8, color));
    p.line_segment([center + vec2(-1., 3.), center + vec2(5., -4.)], Stroke::new(1.8, color));
}
pub fn label(ui: &mut Ui, value: &str, size: f32, color: Color32) {
    ui.add(
        egui::Label::new(egui::RichText::new(value).size(size).line_height(Some(size * 1.38)).color(color))
            .wrap()
            .selectable(false),
    );
}
pub fn card() -> egui::Frame {
    egui::Frame::new().fill(RAIL).corner_radius(12).inner_margin(14).stroke(Stroke::new(1., RULE))
}
/// Lay out diagnostic output in cells using the same packaged glyphs as the page.
pub fn log(ui: &mut Ui, text: &str) {
    let font = FontId::monospace(14.);
    let cell = 11.;
    let columns = (ui.available_width() / cell).floor().max(2.) as usize;
    for line in text.lines() {
        let mut column = 0;
        let mut job = egui::text::LayoutJob::default();
        for ch in line.chars() {
            if ch == '\t' {
                let count = 4 - column % 4;
                job.append(&" ".repeat(count), 0., egui::TextFormat::simple(font.clone(), DIM));
                column += count;
                continue;
            }
            let width = ui.painter().layout_no_wrap(ch.to_string(), font.clone(), DIM).size().x;
            let cells = (width / cell).ceil().max(1.) as usize;
            if column + cells > columns && column > 0 {
                job.append("\n", 0., egui::TextFormat::simple(font.clone(), DIM));
                column = 0;
            }
            let mut format = egui::TextFormat::simple(font.clone(), DIM);
            format.extra_letter_spacing = cells as f32 * cell - width;
            format.line_height = Some(20.);
            job.append(&ch.to_string(), 0., format);
            column += cells;
        }
        ui.add(egui::Label::new(job).wrap());
    }
}
pub fn progress(ui: &mut Ui, target: f32, reset: bool) {
    let value = ui.ctx().animate_value_with_time(ui.scope_id().with("progress"), target, if reset { 0. } else { 0.18 });
    card().show(ui, |ui| {
        ui.set_width(ui.available_width());
        let (rect, res) = ui.allocate_exact_size(vec2(ui.available_width(), 56.), Sense::hover());
        let percent = format!("{:.0}%", value * 100.);
        ui.painter().text(rect.left_center(), Align2::LEFT_CENTER, &percent, FontId::proportional(39.), BALL);
        res.widget_info(|| WidgetInfo::labeled(Role::ProgressIndicator, true, &percent));
        let (bar, _) = ui.allocate_exact_size(vec2(ui.available_width(), 9.), Sense::hover());
        ui.painter().rect_filled(bar, 5, RULE);
        if value > 0. {
            ui.painter().rect_filled(Rect::from_min_size(bar.min, vec2(bar.width() * value, bar.height())), 5, BALL);
        }
        ui.add_space(4.);
    });
}

/// An on/off switch; `name` is what a screen reader says.
pub fn toggle(ui: &mut Ui, on: bool, name: &str, enabled: bool) -> Response {
    let sense = if enabled { Sense::click() } else { Sense::hover() };
    let (rect, response) = ui.allocate_exact_size(vec2(52., 28.), sense);
    let (track, knob) = match (enabled, on) {
        (true, true) => (if response.hovered() { Color32::from_rgb(217, 255, 108) } else { BALL }, INK),
        (true, false) => (if response.hovered() { RULE } else { PANEL }, DIM),
        (false, _) => (PANEL, RULE),
    };
    let p = ui.painter();
    p.rect_filled(rect, 14, track);
    if response.has_focus() || !on || !enabled {
        let focus = response.has_focus();
        let stroke = Stroke::new(if focus { 2. } else { 1. }, if focus { AMBER } else { RULE });
        p.rect_stroke(rect, 14, stroke, StrokeKind::Inside);
    }
    let x = if on { rect.right() - 14. } else { rect.left() + 14. };
    p.circle_filled(pos2(x, rect.center().y), 9., knob);
    response.widget_info(|| WidgetInfo::selected(Role::CheckBox, enabled, on, name));
    if response.gained_focus() {
        response.scroll_to_me(None);
    }
    response
}

/// The values a slider goes through.
#[derive(Clone, Copy)]
pub struct Range {
    pub lo: i64,
    pub hi: i64,
    pub step: i64,
}
impl Range {
    fn at(self, part: f32) -> i64 {
        let step = self.step.max(1);
        let steps = ((self.hi - self.lo) as f32 * part.clamp(0., 1.) / step as f32).round() as i64;
        (self.lo + steps * step).clamp(self.lo, self.hi)
    }
}

/// A slider over whole steps, with its value written beside it. The new value once the player lets go or presses an
/// arrow key; while dragging only the drawing follows.
pub fn slider(ui: &mut Ui, value: i64, range: Range, unit: &str, name: &str, enabled: bool) -> Option<i64> {
    let width = ui.available_width();
    let sense = if enabled { Sense::click_and_drag() } else { Sense::hover() };
    let (rect, response) = ui.allocate_exact_size(vec2(width, 32.), sense);
    let track = Rect::from_min_max(pos2(rect.left() + 9., rect.top()), pos2(rect.right() - 68., rect.bottom()));
    let held = response.id.with("held");
    let mut shown = ui.data(|d| d.get_temp::<i64>(held)).unwrap_or(value);
    if let Some(at) = response.interact_pointer_pos() {
        shown = range.at((at.x - track.left()) / track.width());
        ui.data_mut(|d| d.insert_temp(held, shown));
    }
    let mut chosen = None;
    if response.drag_stopped() || response.clicked() {
        ui.data_mut(|d| d.remove::<i64>(held));
        chosen = Some(shown);
    }
    if enabled && response.has_focus() {
        ui.memory_mut(|m| {
            let filter = egui::EventFilter { horizontal_arrows: true, ..Default::default() };
            m.set_focus_lock_filter(response.id, filter);
        });
        let (left, right) = ui.input(|i| (i.key_pressed(egui::Key::ArrowLeft), i.key_pressed(egui::Key::ArrowRight)));
        if left || right {
            shown = (value + if right { range.step } else { -range.step }).clamp(range.lo, range.hi);
            chosen = Some(shown);
        }
    }
    let part = (shown - range.lo) as f32 / (range.hi - range.lo).max(1) as f32;
    let color = if enabled { BALL } else { RULE };
    let bar = Rect::from_center_size(track.center(), vec2(track.width(), 5.));
    let x = bar.left() + bar.width() * part;
    let p = ui.painter();
    p.rect_filled(bar, 3, RULE);
    p.rect_filled(Rect::from_min_max(bar.min, pos2(x, bar.bottom())), 3, color);
    p.circle_filled(pos2(x, bar.center().y), if response.dragged() { 10. } else { 8. }, color);
    if response.has_focus() {
        p.circle_stroke(pos2(x, bar.center().y), 11., Stroke::new(2., AMBER));
    }
    let text = format!("{shown} {unit}");
    let ink = if enabled { TEXT } else { DIM };
    p.text(rect.right_center(), Align2::RIGHT_CENTER, text.trim_end(), FontId::proportional(15.), ink);
    response.widget_info(|| WidgetInfo::slider(enabled, shown as f64, name));
    if response.gained_focus() {
        response.scroll_to_me(None);
    }
    chosen.filter(|v| *v != value)
}

/// Under the pointer or the arrow keys.
const LIT: Color32 = Color32::from_rgb(51, 62, 71);
/// What a list's field has beside its words: the margin at the left, the arrow at the right.
pub const SELECT_PADDING: f32 = 52.;
pub const SELECT_SIZE: f32 = 15.;
const LIST_MARGIN: f32 = 5.;

/// The id of the open list of the `select` called `name`.
pub fn select_id(name: &str) -> egui::Id {
    egui::Id::unique(("select", name))
}

/// A field showing `current`; opened, a list as wide as the field offers `options`. The index of the one picked.
pub fn select(ui: &mut Ui, name: &str, current: usize, options: &[String], enabled: bool) -> Option<usize> {
    let id = select_id(name);
    let was_open = egui::Popup::is_id_open(ui.ctx(), id);
    let now = options.get(current).map_or("", String::as_str);
    let field = select_field(ui, now, was_open, enabled);
    if !enabled {
        return None;
    }
    let shown = id.with("shown");
    let first = !ui.data(|d| d.get_temp::<bool>(shown)).unwrap_or(false);
    let mut picked = None;
    let frame = egui::Frame::new()
        .fill(PANEL)
        .corner_radius(10)
        .inner_margin(LIST_MARGIN)
        .stroke(Stroke::new(1., RULE))
        .shadow(egui::Shadow { offset: [0, 6], blur: 18, spread: 0, color: Color32::from_black_alpha(120) });
    let inside = field.rect.width() - 2. * (LIST_MARGIN + 1.);
    let list = egui::Popup::menu(&field).id(id).gap(5.).width(inside).frame(frame).show(|ui| {
        ui.set_width(inside);
        egui::ScrollArea::vertical().max_height(292.).show(ui, |ui| {
            ui.spacing_mut().item_spacing.y = 2.;
            for (i, option) in options.iter().enumerate() {
                let item = select_item(ui, option, i == current);
                if first && i == current {
                    item.request_focus(); // the arrow keys start here
                    item.scroll_to_me(Some(egui::Align::Center));
                }
                if item.clicked() {
                    picked = Some(i);
                    ui.close();
                }
            }
        });
    });
    ui.data_mut(|d| d.insert_temp(shown, list.is_some()));
    // closed from the keyboard, the keys go on from the field
    let keyboard = ui.input(|i| i.key_pressed(egui::Key::Escape) || i.key_pressed(egui::Key::Enter));
    if keyboard && was_open && !egui::Popup::is_id_open(ui.ctx(), id) {
        field.request_focus();
    }
    picked.filter(|i| *i != current)
}

fn select_field(ui: &mut Ui, now: &str, open: bool, enabled: bool) -> Response {
    let width = ui.available_width().min(320.);
    let galley = wrapped(ui, now, SELECT_SIZE, width - SELECT_PADDING);
    let sense = if enabled { Sense::click() } else { Sense::hover() };
    let (rect, response) = ui.allocate_exact_size(vec2(width, (galley.size().y + 16.).max(38.)), sense);
    let edge = match (response.has_focus(), open, response.hovered() && enabled) {
        (true, false, _) => Stroke::new(2., AMBER),
        (_, true, _) => Stroke::new(1.5, BALL),
        (_, _, true) => Stroke::new(1., DIM),
        _ => Stroke::new(1., RULE),
    };
    let p = ui.painter();
    p.rect_filled(rect, 8, PANEL);
    p.rect_stroke(rect, 8, edge, StrokeKind::Inside);
    let middle = pos2(rect.right() - 20., rect.center().y);
    let (ends, tip) = if open { (2., -2.5) } else { (-2., 2.5) };
    let arrow = Stroke::new(1.6, if open { BALL } else { DIM });
    p.line_segment([middle + vec2(-4.5, ends), middle + vec2(0., tip)], arrow);
    p.line_segment([middle + vec2(0., tip), middle + vec2(4.5, ends)], arrow);
    let at = pos2(rect.left() + 14., rect.center().y - galley.size().y / 2.);
    p.galley_with_override_text_color(at, galley, if enabled { TEXT } else { DIM });
    response.widget_info(|| WidgetInfo::labeled(Role::ComboBox, enabled, now));
    if response.gained_focus() {
        response.scroll_to_me(None);
    }
    response
}

/// One line of an open list; its words start where the field's do.
fn select_item(ui: &mut Ui, name: &str, current: bool) -> Response {
    let width = ui.available_width();
    let galley = wrapped(ui, name, SELECT_SIZE, width - 44.);
    let (rect, response) = ui.allocate_exact_size(vec2(width, (galley.size().y + 14.).max(34.)), Sense::click());
    // one line is lit: the pointer takes the keys' place when it moves
    if response.hovered() && ui.input(|i| i.pointer.is_moving()) {
        response.request_focus();
    }
    let p = ui.painter();
    if response.has_focus() || response.hovered() {
        p.rect_filled(rect, 6, if response.is_pointer_button_down_on() { RULE } else { LIT });
    }
    if current {
        tick(p, pos2(rect.right() - 16., rect.center().y), BALL);
    }
    let at = pos2(rect.left() + 14. - LIST_MARGIN - 1., rect.center().y - galley.size().y / 2.);
    p.galley_with_override_text_color(at, galley, if current { BALL } else { TEXT });
    response.widget_info(|| WidgetInfo::selected(Role::Button, true, current, name));
    if response.gained_focus() {
        response.scroll_to_me(None);
    }
    response
}
