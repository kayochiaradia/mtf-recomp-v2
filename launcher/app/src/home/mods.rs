//! The mods page: the mods in the player's folder, each with its switch.
//! doc: docs/dev/reference/mods.md#the-launchers-page

use egui::{Align, Layout, Rect, Sense, Stroke, Ui, UiBuilder, pos2, vec2};
use mtf_launcher_core::home::Home;
use mtf_launcher_core::mods::Mod;
use mtf_launcher_core::texts::HOME_PREFIX;
use mtf_ui::appearance::*;
use mtf_ui::controls::{self, ButtonStyle, button, card, label, wrapped};

use super::screen::Action;
use super::settings::{ROWS_MARGIN, fade};

pub fn page(ui: &mut Ui, home: &Home) -> Option<Action> {
    let mut act = None;
    let area = ui.max_rect();
    label(ui, &home.text("mods"), 30., TEXT);
    label(ui, &home.text("mods-help"), 14.5, DIM);
    if let Some(note) = &home.mods_note {
        label(ui, &note.text, 14.5, if note.done { BALL } else { ERROR });
    }
    ui.add_space(8.);
    let foot = Rect::from_min_max(pos2(area.left(), area.bottom() - 40.), area.max);
    let content = Rect::from_min_max(ui.cursor().min, pos2(area.right(), foot.top() - 14.));
    let mut body = ui.new_child(UiBuilder::new().max_rect(content).id_salt("mods"));
    let scrolled = egui::ScrollArea::vertical().auto_shrink([false, false]).show(&mut body, |ui| {
        card().inner_margin(ROWS_MARGIN).show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.spacing_mut().item_spacing.y = 0.;
            if home.mods.is_empty() {
                ui.add_space(14.);
                label(ui, &home.text("mods-none"), 15., TEXT);
                ui.add_space(14.);
            }
            for (i, m) in home.mods.iter().enumerate() {
                row(ui, m, home, i == 0, &mut act);
            }
        });
    });
    if scrolled.state.clamped_offset().y + scrolled.inner_rect.height() < scrolled.content_size.y - 1. {
        fade(ui, scrolled.inner_rect);
    }
    let mut foot =
        ui.new_child(UiBuilder::new().max_rect(foot).id_salt("foot").layout(Layout::left_to_right(Align::Center)));
    if button(&mut foot, &home.text("mods-add"), ButtonStyle::Primary, !home.locked()).clicked() {
        act = Some(Action::AddMod);
    }
    if button(&mut foot, &home.text("mods-folder"), ButtonStyle::Secondary, true).clicked() {
        act = Some(Action::Open(home.folders.mods.clone()));
    }
    act
}

fn row(ui: &mut Ui, m: &Mod, home: &Home, first: bool, act: &mut Option<Action>) {
    let width = ui.available_width();
    let title = wrapped(ui, &m.name, 16., width - 90.);
    let files = home.texts.fill(&format!("{HOME_PREFIX}mods-files"), &[("count", &m.files.to_string())]);
    let about = wrapped(ui, &files, 13.5, width - 90.);
    let height = title.size().y + about.size().y + 3.;
    let (rect, _) = ui.allocate_exact_size(vec2(width, height.max(40.) + 18.), Sense::hover());
    let p = ui.painter();
    if !first {
        p.hline(rect.x_range(), rect.top(), Stroke::new(1., RULE.gamma_multiply(0.6)));
    }
    let top = rect.center().y - height / 2.;
    let below = top + title.size().y + 3.;
    p.galley_with_override_text_color(pos2(rect.left(), top), title, TEXT);
    p.galley_with_override_text_color(pos2(rect.left(), below), about, DIM);
    let layout = Layout::right_to_left(Align::Center);
    let mut ui = ui.new_child(UiBuilder::new().max_rect(rect).id_salt(&m.name).layout(layout));
    if controls::toggle(&mut ui, m.on, &m.name, !home.locked()).clicked() {
        *act = Some(Action::TurnMod(m.name.clone(), !m.on));
    }
}
