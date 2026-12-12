//! The wizard layout. Both the window and the reference renderer call draw.
//! doc: docs/dev/reference/setup-program.md#approval-pictures
use crate::{
    appearance::*,
    controls::{self, ButtonStyle, button, card, label},
    view::{Offer, Snapshot},
};
use egui::{Align, Color32, Layout, Rect, Sense, Stroke, Ui, UiBuilder, pos2, vec2};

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
    let current = v.languages.iter().find(|(id, _)| *id == v.lang).map_or(v.lang.as_str(), |(_, n)| n);
    let toggle = button(ui, current, ButtonStyle::Select, true);
    egui::Popup::menu(&toggle).width(toggle.rect.width()).frame(card()).show(|ui| {
        egui::ScrollArea::vertical().max_height(250.).show(ui, |ui| {
            for (code, name) in &v.languages {
                if button(ui, name, if *code == v.lang { ButtonStyle::Primary } else { ButtonStyle::Secondary }, true)
                    .clicked()
                {
                    *act = Some(("language", code.to_string()));
                    ui.close();
                }
            }
        });
    });
}
/// One licence card; `min_height` is the tallest card of the row so neighbours end on the same line.
fn offer(ui: &mut Ui, item: &Offer, act: &mut Option<Action>, min_height: f32) -> f32 {
    let card = card().show(ui, |ui| {
        ui.set_width(ui.available_width());
        ui.set_min_height((min_height - 28.).max(0.));
        label(ui, &item.id.to_uppercase(), 19., BALL);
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
/// A cropped court and the package mark frame the introduction without competing with the text.
fn welcome(ui: &mut Ui, v: &Snapshot, assets: &Appearance) {
    let hero = egui::Frame::new()
        .fill(Color32::from_rgb(27, 36, 36))
        .stroke(Stroke::new(1., Color32::from_rgb(61, 78, 71)))
        .corner_radius(14)
        .inner_margin(24);
    let area = hero
        .show(ui, |ui| {
            let width = ui.available_width();
            ui.set_width(width);
            ui.set_min_height(if width > 720. { 130. } else { 110. });
            let mut copy = ui.new_child(
                UiBuilder::new().max_rect(Rect::from_min_size(ui.next_widget_position(), vec2(width * 0.74, 0.))),
            );
            for row in &v.rows {
                let (size, color) = match row.kind {
                    "metric" => (19., BALL),
                    "warning" | "error" => (16., AMBER),
                    _ => (18., TEXT),
                };
                label(&mut copy, &row.text, size, color);
                copy.add_space(6.);
            }
            ui.advance_cursor_after_rect(copy.min_rect());
        })
        .response
        .rect;
    let art = Rect::from_min_max(pos2(area.right() - area.width() * 0.22, area.top() + 9.), area.max - vec2(9., 9.));
    let p = ui.painter().with_clip_rect(art.intersect(ui.clip_rect()));
    for i in 0..4 {
        let x = art.left() + i as f32 * 46.;
        p.line_segment(
            [pos2(x, art.top() - 5.), pos2(x - 64., art.bottom() + 5.)],
            Stroke::new(1., Color32::from_rgb(63, 79, 71)),
        );
    }
    p.hline(art.x_range(), art.center().y, Stroke::new(1., Color32::from_rgb(63, 79, 71)));
    let size = art.width().min(art.height()).min(110.);
    p.image(
        assets.logo.id(),
        Rect::from_center_size(art.center(), vec2(size, size)),
        Rect::from_min_max(egui::Pos2::ZERO, pos2(1., 1.)),
        Color32::WHITE,
    );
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
    fn body(&mut self, ui: &mut Ui, v: &Snapshot, assets: &Appearance, act: &mut Option<Action>) {
        ui.spacing_mut().item_spacing.y = 8.;
        if v.page == "progress" {
            controls::progress(ui, v.fraction, v.fraction < self.last_fraction);
            self.last_fraction = v.fraction;
        }
        if v.page == "welcome" {
            welcome(ui, v, assets);
            ui.add_space(14.);
        } else {
            rows(ui, v);
        }
        ui.add_space(4.);
        match v.page {
            "welcome" => language(ui, v, act),
            "copy" | "location" => {
                card().show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    if v.page == "copy" {
                        label(ui, &v.drop, 16., DIM);
                    }
                    ui.horizontal_wrapped(|ui| {
                        if v.page == "copy" && button(ui, &v.file, ButtonStyle::Secondary, !v.busy).clicked() {
                            *act = Some(("file", String::new()));
                        }
                        if button(ui, &v.folder, ButtonStyle::Secondary, !v.busy).clicked() {
                            *act = Some(("folder", String::new()));
                        }
                    });
                });
            }
            "engines" => {
                // The row height is remembered between passes: the first pass measures, the repeat equalises.
                let key = ui.scope_id().with(("offer-row-height", ui.available_width() as i32, v.lang.as_str()));
                let known: f32 = ui.data(|d| d.get_temp(key)).unwrap_or(0.);
                let tallest = ui.columns(v.offers.len().clamp(1, 2), |columns| {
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
        let pad = if rect.width() < 1100. { 24. } else { 44. };
        let main = Rect::from_min_max(pos2(side.right() + pad, rect.top() + pad), rect.max - vec2(pad, pad));
        let mut top = ui.new_child(UiBuilder::new().max_rect(main).id_salt(v.page));
        let stripe = top.allocate_exact_size(vec2(38., 4.), Sense::hover()).0;
        top.painter().rect_filled(stripe, 2, BALL);
        top.add_space(10.);
        label(&mut top, &v.title, if rect.width() < 1100. { 32. } else { 40. }, TEXT);
        top.add_space(if rect.height() < 680. { 6. } else { 18. });
        let mut act = None;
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
        egui::ScrollArea::vertical()
            .auto_shrink([false, false])
            .show(&mut body, |ui| self.body(ui, v, assets, &mut act));
        act
    }
}
