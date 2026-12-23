//! The pictures of the game in Steam's library: the mark over a court, drawn at any size as the window is.
//! doc: docs/dev/reference/launcher.md#add-to-steam

use std::path::Path;

use egui::{Color32, FontId, Rect, Stroke, Ui, pos2, vec2};
use mtf_ui::appearance::{Appearance, TEXT};
use mtf_ui::picture;

use super::screen::{COURT, COURT_LINE};

/// Writes the picture of a size to `to`; `dir`, the launcher's folder, has the fonts and the mark.
pub fn write(dir: &Path, name: &str, size: (usize, usize), to: &Path) -> Result<(), String> {
    let frame = picture::render(dir, "en", size, |ui, assets| draw(ui, name, assets)).map_err(|e| e.to_string())?;
    let part = to.with_extension("part");
    picture::save(&frame, &part).map_err(|e| e.to_string())?;
    std::fs::rename(&part, to).map_err(|e| e.to_string())
}

fn draw(ui: &mut Ui, name: &str, assets: &Appearance) {
    let rect = ui.max_rect();
    let p = ui.painter();
    let unit = rect.width().min(rect.height());
    p.rect_filled(rect, 0, COURT);
    let middle = rect.center();
    let (far, near) = (rect.top() + rect.height() * 0.16, rect.bottom() + unit * 0.1);
    // x across the court (-1 to 1) and y along it (0 the net, 1 the baseline), in perspective
    let at = |x: f32, y: f32| {
        pos2(middle.x + x * unit * (0.42 + 0.7 * y * y), far + (near - far) * (y * y * 0.55 + y * 0.45))
    };
    let line = Stroke::new(unit * 0.006, COURT_LINE);
    for x in [-1., -0.75, 0.75, 1.] {
        p.line_segment([at(x, 0.), at(x, 1.)], line);
    }
    p.line_segment([at(-0.75, 0.5), at(0.75, 0.5)], line);
    p.line_segment([at(0., 0.), at(0., 0.5)], line);
    p.line_segment([at(-1.12, 0.), at(1.12, 0.)], Stroke::new(unit * 0.012, COURT_LINE));
    // the hero is behind Steam's own title: the mark alone
    let titled = rect.width() < rect.height() * 3.;
    let mark = Rect::from_center_size(middle - vec2(0., if titled { unit * 0.1 } else { 0. }), vec2(unit, unit) * 0.46);
    p.image(assets.logo.id(), mark, Rect::from_min_max(egui::Pos2::ZERO, pos2(1., 1.)), Color32::WHITE);
    if titled {
        let title = p.layout_no_wrap(name.into(), FontId::proportional(unit * 0.105), TEXT);
        let top = mark.bottom() + unit * 0.06;
        p.galley(pos2(middle.x - title.size().x / 2., top), title, TEXT);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use mtf_launcher_core::steam::PICTURES;

    #[test]
    fn each_picture_is_a_png_of_the_size_steam_asks_for() {
        let build = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../build");
        let dir = std::env::temp_dir().join(format!("mtf-cover-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        for (suffix, size) in PICTURES {
            let to = dir.join(format!("7{suffix}"));
            write(&build, "MTF Recomp", size, &to).unwrap();
            let png = std::fs::read(&to).unwrap();
            let number = |at: usize| u32::from_be_bytes(png[at..at + 4].try_into().unwrap()) as usize;
            assert_eq!((&png[..4], number(16), number(20)), (&b"\x89PNG"[..], size.0, size.1), "{suffix}");
        }
        assert_eq!(std::fs::read_dir(&dir).unwrap().count(), PICTURES.len()); // nothing half-written stays
        std::fs::remove_dir_all(dir).unwrap();
    }
}
