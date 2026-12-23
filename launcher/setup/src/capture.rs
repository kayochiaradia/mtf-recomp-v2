//! Render synthetic states with the same fonts, layout, tessellation and rasterizer as a live window.
//! doc: docs/dev/reference/setup-program.md#approval-pictures
use crate::{engine::Failure, screen::Screen, view::Snapshot};
use mtf_ui::{picture, raster::Frame};
use std::path::Path;

fn render(root: &Path, v: &Snapshot) -> Result<Frame, Failure> {
    let mut screen = Screen::default();
    Ok(picture::render(root, &v.lang, (1280, 800), |ui, assets| {
        screen.draw(ui, v, assets);
    })?)
}
pub fn save(root: &Path, v: &Snapshot, path: &Path) -> Result<(), Failure> {
    Ok(picture::save(&render(root, v)?, path)?)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{demo, options::Options, view};
    use egui::{Context, Pos2, Rect, vec2};
    use mtf_launcher_core::texts::{Texts, languages};
    use mtf_ui::{
        appearance::{Appearance, INK, read_png},
        check,
        picture::{input, paint},
        raster::Painter,
    };
    use std::{collections::BTreeSet, fs, path::PathBuf, time::Instant};

    fn root() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
    }
    fn snapshot(state: &str, lang: &str) -> Snapshot {
        let mut opts = Options::parse([], Path::new("."), None).unwrap();
        opts.game = Some("Mario Tennis Fever.nup".into());
        opts.install = "MTF Recomp".into();
        view::snapshot(&demo::model(state).unwrap(), &opts, &Texts::setup(lang))
    }
    #[test]
    fn ellipsis_tracks_the_language_in_an_open_window() {
        let ctx = Context::default();
        let assets = Appearance::load(&ctx, &root().join("build")).unwrap();
        for (lang, centered) in [
            ("en", false),
            ("ja", true),
            ("pt-BR", false),
            ("ko", true),
            ("zh-Hans", true),
            ("zh-Hant", true),
            ("ru", false),
        ] {
            assets.language(&ctx, lang);
            let mut out = ctx.run_ui(input(960, 600, 0.), |ui| {
                let text = ui.painter().layout_no_wrap(".…".into(), egui::FontId::proportional(40.), INK);
                let glyphs = &text.rows[0].glyphs;
                let rise = glyphs[0].uv_rect.offset.y - glyphs[1].uv_rect.offset.y;
                if centered {
                    assert!(rise > 8., "{lang} ellipsis rose {rise} points above the period");
                } else {
                    assert!(rise.abs() <= 1., "{lang} ellipsis rose {rise} points above the period");
                }
            });
            out.textures_delta.clear();
        }
    }
    #[test]
    fn every_catalogue_character_has_a_packaged_glyph() {
        let ctx = Context::default();
        let assets = Appearance::load(&ctx, &root().join("build")).unwrap();
        for lang in languages() {
            let values: std::collections::BTreeMap<String, String> =
                serde_json::from_slice(&fs::read(root().join(format!("assets/strings/{lang}.json"))).unwrap()).unwrap();
            let alphabet: BTreeSet<_> = values
                .values()
                .flat_map(|s| s.chars())
                .chain(snapshot("welcome", lang).languages.iter().flat_map(|(_, s)| s.chars()))
                .filter(|c| !c.is_control())
                .collect();
            assets.language(&ctx, lang);
            let mut out = ctx.run_ui(input(960, 600, 0.), |ui| {
                ui.fonts_mut(|fonts| {
                    for &c in &alphabet {
                        assert!(
                            fonts.has_glyph(&egui::FontId::proportional(16.), c),
                            "{lang} lacks {c} (U+{:04X})",
                            c as u32
                        );
                    }
                })
            });
            out.textures_delta.clear();
        }
    }
    #[test]
    fn every_state_fits_at_both_window_sizes() {
        let ctx = Context::default();
        let assets = Appearance::load(&ctx, &root().join("build")).unwrap();
        for lang in languages() {
            assets.language(&ctx, lang);
            for (w, h, scale) in [(960, 600, 1.), (1280, 800, 1.), (960, 600, 1.5), (1280, 800, 2.), (960, 600, 3.)] {
                for &state in demo::STATES {
                    let v = snapshot(state, lang);
                    let mut screen = Screen::default();
                    let draw = |ui: &mut egui::Ui| {
                        screen.draw(ui, &v, &assets);
                    };
                    let mut raw = input(w, h, 1.);
                    raw.viewports.get_mut(&egui::ViewportId::ROOT).unwrap().native_pixels_per_point = Some(scale);
                    let mut out = ctx.run_ui(raw, draw);
                    out.textures_delta.clear();
                    assert_eq!(out.pixels_per_point, scale);
                    let viewport = Rect::from_min_size(Pos2::ZERO, vec2(w as f32, h as f32));
                    let seen = check::layout(&format!("{lang}/{state} {w}x{h}"), &out, viewport, v.page == "prepare");
                    let mut required = vec![v.title.as_str(), v.brand.as_str()];
                    match v.page {
                        "prepare" => {
                            required.extend([v.language_label.as_str(), v.file.as_str(), v.folder.as_str()]);
                            for part in [&v.copy, &v.place] {
                                required.push(&part.title);
                                required.extend(part.rows.iter().map(|r| r.text.as_str()));
                            }
                            required.extend(v.ticks.iter().map(|t| t.text.as_str()));
                        }
                        "progress" | "failed" => required.push(&v.details_label),
                        _ => (),
                    }
                    required.extend(v.nav.iter().map(|(_, s)| s.as_str()));
                    required.extend(v.rows.iter().map(|row| row.text.as_str()));
                    required.extend(v.buttons.iter().map(|b| b.text.as_str()));
                    if v.page == "engines" {
                        for item in &v.offers {
                            required.extend([
                                item.name.as_str(),
                                item.caption.as_str(),
                                item.license.as_str(),
                                item.files.as_str(),
                            ]);
                        }
                    }
                    for label in required.into_iter().filter(|s| !s.is_empty()) {
                        assert!(seen.contains(&label), "{lang}/{state} {w}x{h}: missing {label:?}");
                    }
                }
            }
        }
    }
    #[test]
    fn approval_pictures_match_every_rgb_pixel() {
        for lang in ["en", "pt-BR", "ja", "ru", "zh-Hans"] {
            let states = if matches!(lang, "en" | "pt-BR") { demo::STATES } else { &["welcome", "progress", "failed"] };
            for state in states {
                let frame = render(&root().join("build"), &snapshot(state, lang)).unwrap();
                let path = root().join(format!("docs/images/setup/{lang}-{state}.png"));
                let (info, expected) = read_png(&path).unwrap();
                assert_eq!((info.width, info.height, info.color_type), (1280, 800, png::ColorType::Rgb));
                let actual = frame.rgb();
                let mismatch = actual.iter().zip(&expected).position(|(a, b)| a != b);
                assert_eq!(mismatch, None, "{lang}-{state}: first differing RGB byte");
                assert_eq!(actual.len(), expected.len());
            }
        }
    }
    #[test]
    #[ignore = "measure release CPU frame times explicitly on an idle machine"]
    fn measure_progress_frames() {
        let ctx = Context::default();
        let assets = Appearance::load(&ctx, &root().join("build")).unwrap();
        assets.language(&ctx, "en");
        let mut painter = Painter::default();
        let mut screen = Screen::default();
        let v = snapshot("progress-warning", "en");
        for (w, h) in [(1280, 800), (3840, 2160)] {
            let mut frame = Frame::new(w, h);
            let mut times = vec![];
            for i in 0..31 {
                let now = Instant::now();
                let mut out = ctx.run_ui(input(w, h, i as f64 / 60.), |ui| {
                    screen.draw(ui, &v, &assets);
                });
                paint(&ctx, &mut painter, &mut frame, &mut out);
                if i > 0 {
                    times.push(now.elapsed());
                }
            }
            times.sort();
            println!("{w}x{h} CPU layout + tessellation + raster, median {:?}, p95 {:?}", times[15], times[28]);
        }
    }
}
