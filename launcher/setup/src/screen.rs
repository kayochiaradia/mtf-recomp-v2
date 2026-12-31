//! The wizard layout. Both the window and the reference renderer call draw.
//! doc: docs/dev/reference/setup-program.md#approval-pictures
use crate::view::{Offer, Section, Snapshot};
use egui::{Align, Color32, Layout, Rect, Sense, Stroke, Ui, UiBuilder, pos2, vec2};
use mtf_ui::{
    appearance::*,
    controls::{self, ButtonStyle, button, card, label},
};

#[derive(Default)]
pub struct Screen {
    pub details: bool,
    last_fraction: f32,
}
pub type Action = (&'static str, String);
fn rail(ui: &mut Ui, v: &Snapshot, assets: &Appearance) {
    let rect = ui.max_rect();
    ui.painter().rect_filled(rect, 0, RAIL);
    ui.add_space(32.);
    egui::Frame::new().inner_margin(egui::Margin::symmetric(22, 0)).show(ui, |ui| {
        ui.horizontal(|ui| {
            ui.image((assets.logo.id(), vec2(44., 44.)));
            label(ui, &v.brand, 19., TEXT);
        });
        ui.add_space(38.);
        let current = v.nav.iter().position(|(key, _)| *key == v.page).unwrap_or(v.nav.len() - 1);
        for (i, (_, name)) in v.nav.iter().enumerate() {
            let galley = controls::wrapped(ui, name, 15., ui.available_width() - 48.);
            let (r, response) =
                ui.allocate_exact_size(vec2(ui.available_width(), (galley.size().y + 14.).max(48.)), Sense::hover());
            let center = pos2(r.left() + 17., r.center().y);
            let p = ui.painter();
            if i == current {
                p.rect_filled(r, 8, PANEL);
            }
            let done = i < current || v.page == "done";
            let color = if i == current || done { BALL } else { DIM };
            p.circle_stroke(center, 9., Stroke::new(1.4, color));
            if done {
                controls::tick(p, center, color);
            } else if i == current {
                p.circle_filled(center, 4., BALL);
            }
            p.galley_with_override_text_color(
                pos2(r.left() + 37., center.y - galley.size().y / 2.),
                galley,
                if i == current { TEXT } else { DIM },
            );
            response.widget_info(|| egui::WidgetInfo::labeled(egui::Role::Label, true, name));
        }
    });
}
fn language(ui: &mut Ui, v: &Snapshot, act: &mut Option<Action>) {
    label(ui, &v.language_label, 15., DIM);
    let current = v.languages.iter().position(|(id, _)| *id == v.lang).unwrap_or(0);
    let names: Vec<_> = v.languages.iter().map(|(_, name)| name.to_string()).collect();
    if let Some((code, _)) = controls::select(ui, "language", current, &names, true).and_then(|i| v.languages.get(i)) {
        *act = Some(("language", code.to_string()));
    }
}
/// One licence card; `min_height` is the tallest card of the row so neighbours end on the same line.
fn offer(ui: &mut Ui, item: &Offer, act: &mut Option<Action>, min_height: f32) -> f32 {
    let card = card().show(ui, |ui| {
        ui.set_width(ui.available_width());
        ui.set_min_height((min_height - 28.).max(0.));
        label(ui, &item.name, 19., BALL);
        if button(ui, &item.caption, ButtonStyle::Check(item.checked), true).clicked() {
            *act = Some(("toggle", item.id.clone()));
        }
        label(ui, &item.files, 13., DIM);
        if button(ui, &item.license, ButtonStyle::Secondary, true).clicked() {
            *act = Some(("url", item.url.clone()));
        }
    });
    card.response.rect.height()
}
/// Width of the buttons that change a path.
const CHOOSE: f32 = 206.;

/// One choice of the first page: what is known at the left, the buttons that change it at the right.
fn section(ui: &mut Ui, v: &Section, buttons: &[(&'static str, &str)], on: bool, act: &mut Option<Action>) {
    card().show(ui, |ui| {
        ui.set_width(ui.available_width());
        ui.spacing_mut().item_spacing.y = 8.;
        ui.horizontal_top(|ui| {
            let words = ui.available_width() - CHOOSE - 16.;
            ui.vertical(|ui| {
                ui.set_width(words);
                ui.spacing_mut().item_spacing.y = 4.;
                label(ui, &v.title, 17., TEXT);
                for row in &v.rows {
                    let color = match row.kind {
                        "success" => BALL,
                        "error" => ERROR,
                        "path" => TEXT,
                        _ => DIM,
                    };
                    label(ui, &row.text, 14.5, color);
                }
            });
            ui.with_layout(Layout::top_down(Align::Max), |ui| {
                ui.set_width(CHOOSE);
                for (id, text) in buttons {
                    if button(ui, text, ButtonStyle::Secondary, on).clicked() {
                        *act = Some((id, String::new()));
                    }
                }
            });
        });
    });
}
fn prepare(ui: &mut Ui, v: &Snapshot, act: &mut Option<Action>) {
    for row in &v.rows {
        let (size, color) = match row.kind {
            "body" => (15.5, DIM),
            "metric" => (15.5, TEXT),
            "warning" | "error" => (15.5, AMBER),
            _ => (15., DIM),
        };
        label(ui, &row.text, size, color);
    }
    ui.add_space(6.);
    ui.spacing_mut().item_spacing.y = 12.;
    section(ui, &v.copy, &[("file", &v.file), ("folder", &v.folder)], !v.busy, act);
    section(ui, &v.place, &[("location", &v.folder)], !v.busy, act);
    for pair in v.ticks.chunks(2) {
        ui.columns(pair.len(), |columns| {
            for (ui, tick) in columns.iter_mut().zip(pair) {
                if button(ui, &tick.text, ButtonStyle::Check(tick.on), true).clicked() {
                    *act = Some(("toggle", tick.id.into()));
                }
            }
        });
    }
}
fn rows(ui: &mut Ui, v: &Snapshot) {
    for row in &v.rows {
        let (size, color) = match row.kind {
            "success" => (17., BALL),
            "error" => (16., ERROR),
            "warning" => (16., AMBER),
            "time" => (15., DIM),
            "metric" | "subhead" => (19., TEXT),
            "path" => (16., DIM),
            _ => (18., TEXT),
        };
        if matches!(row.kind, "success" | "warning" | "error") {
            let fill = match row.kind {
                "success" => Color32::from_rgb(32, 43, 29),
                "warning" => Color32::from_rgb(47, 38, 25),
                _ => Color32::from_rgb(48, 33, 31),
            };
            card().fill(fill).stroke(Stroke::new(1., color.gamma_multiply(0.6))).show(ui, |ui| {
                ui.set_width(ui.available_width());
                label(ui, &row.text, size, color);
            });
        } else {
            label(ui, &row.text, size, color);
        }
    }
}
impl Screen {
    fn body(&mut self, ui: &mut Ui, v: &Snapshot, act: &mut Option<Action>) {
        ui.spacing_mut().item_spacing.y = 8.;
        if v.page == "progress" {
            controls::progress(ui, v.fraction, v.fraction < self.last_fraction);
            self.last_fraction = v.fraction;
        }
        if v.page == "prepare" {
            prepare(ui, v, act);
        } else {
            rows(ui, v);
        }
        ui.add_space(4.);
        match v.page {
            "engines" => {
                // The row height is remembered between passes: the first pass measures, the repeat equalises.
                let key = ui.scope_id().with(("offer-row-height", ui.available_width() as i32, v.lang.as_str()));
                let known: f32 = ui.data(|d| d.get_temp(key)).unwrap_or(0.);
                let tallest = ui.columns(v.offers.len().clamp(1, 3), |columns| {
                    let count = columns.len();
                    let mut tallest = 0_f32;
                    for (index, item) in v.offers.iter().enumerate() {
                        tallest = tallest.max(offer(&mut columns[index % count], item, act, known));
                    }
                    tallest
                });
                if tallest > known + 0.5 {
                    ui.data_mut(|d| d.insert_temp(key, tallest));
                    ui.ctx().request_discard("equalise the licence cards");
                }
            }
            "failed" | "progress" => {
                if button(ui, &v.details_label, ButtonStyle::Secondary, true).clicked() {
                    self.details = !self.details;
                    *act = Some(("details", if self.details { "1" } else { "0" }.into()));
                }
                if self.details {
                    card().show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        controls::log(ui, &format!("{}\n{}", v.log, v.details));
                    });
                }
            }
            _ => (),
        }
    }
    pub fn draw(&mut self, ui: &mut Ui, v: &Snapshot, assets: &Appearance) -> Option<Action> {
        let rect = ui.max_rect();
        ui.painter().rect_filled(rect, 0, INK);
        let rail_width = (rect.width() * 0.23).clamp(220., 286.);
        let side = Rect::from_min_size(rect.min, vec2(rail_width, rect.height()));
        rail(&mut ui.new_child(UiBuilder::new().max_rect(side)), v, assets);
        let mut act = None;
        if v.page == "prepare" {
            let foot = Rect::from_min_max(pos2(side.left() + 22., side.bottom() - 96.), side.max - vec2(22., 24.));
            language(&mut ui.new_child(UiBuilder::new().max_rect(foot).id_salt("language")), v, &mut act);
        }
        let pad = if rect.width() < 1100. { 24. } else { 44. };
        let main = Rect::from_min_max(pos2(side.right() + pad, rect.top() + pad), rect.max - vec2(pad, pad));
        let mut top = ui.new_child(UiBuilder::new().max_rect(main).id_salt(v.page));
        let stripe = top.allocate_exact_size(vec2(38., 4.), Sense::hover()).0;
        top.painter().rect_filled(stripe, 2, BALL);
        top.add_space(10.);
        label(&mut top, &v.title, if rect.width() < 1100. { 32. } else { 40. }, TEXT);
        top.add_space(if rect.height() < 680. { 6. } else { 18. });
        let footer = Rect::from_min_max(pos2(main.left(), main.bottom() - 45.), main.max);
        ui.painter().hline(main.x_range(), footer.top() - 12., Stroke::new(1., RULE));
        let mut foot = ui.new_child(UiBuilder::new().max_rect(footer).layout(Layout::right_to_left(Align::Center)));
        for (i, b) in v.buttons.iter().rev().enumerate() {
            if button(&mut foot, &b.text, if i == 0 { ButtonStyle::Primary } else { ButtonStyle::Secondary }, b.on)
                .clicked()
            {
                act = Some((b.id, String::new()));
            }
        }
        let content = Rect::from_min_max(top.cursor().min, pos2(main.right(), footer.top() - 20.));
        let mut body = ui.new_child(UiBuilder::new().max_rect(content).id_salt(("body", v.page)));
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(&mut body, |ui| self.body(ui, v, &mut act));
        act
    }
}
