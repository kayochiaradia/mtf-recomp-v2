//! Keyboard-operable controls painted in the menu palette.
//! doc: docs/dev/reference/setup-program.md#the-window
use crate::appearance::*;
use egui::{Align2, Color32, FontId, Rect, Response, Role, Sense, Stroke, StrokeKind, Ui, WidgetInfo, pos2, vec2};

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum ButtonStyle {
    Primary,
    Secondary,
    Select,
    Check(bool),
}

pub fn wrapped(ui: &Ui, text: &str, size: f32, width: f32) -> std::sync::Arc<egui::Galley> {
    let mut job = egui::text::LayoutJob::default();
    job.wrap.max_width = width;
    let mut format = egui::TextFormat::simple(FontId::proportional(size), TEXT);
    format.line_height = Some(size * 1.3);
    job.append(text, 0., format);
    ui.painter().layout_job(job)
}
pub fn button(ui: &mut Ui, label: &str, style: ButtonStyle, enabled: bool) -> Response {
    let marker = matches!(style, ButtonStyle::Select | ButtonStyle::Check(_));
    let padding = if marker { 54. } else { 32. };
    let max = ui.available_width().max(padding + 10.);
    let galley =
        wrapped(ui, label, 16., if style == ButtonStyle::Select { max.min(310.) - padding } else { max - padding });
    let width = if matches!(style, ButtonStyle::Check(_)) {
        max
    } else if style == ButtonStyle::Select {
        max.min(310.)
    } else {
        (galley.size().x + padding).max(88.).min(max)
    };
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
        (_, _, true, _) => Color32::from_rgb(51, 62, 71),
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
    if style == ButtonStyle::Select {
        let mid = pos2(rect.right() - 22., rect.center().y);
        p.line_segment([mid + vec2(-4., -2.), mid + vec2(0., 2.)], Stroke::new(1.6, DIM));
        p.line_segment([mid + vec2(0., 2.), mid + vec2(4., -2.)], Stroke::new(1.6, DIM));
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
