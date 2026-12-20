//! Render synthetic states with the same fonts, layout, tessellation and rasterizer as a live window.
//! doc: docs/dev/reference/setup-program.md#approval-pictures
use crate::{
    appearance::{Appearance, INK},
    engine::Failure,
    raster::{Frame, Painter},
    screen::Screen,
    view::Snapshot,
};
use egui::{Context, Pos2, RawInput, Rect, vec2};
use std::{fs::File, io::BufWriter, path::Path};

pub fn paint(ctx: &Context, painter: &mut Painter, frame: &mut Frame, out: &mut egui::FullOutput) {
    let primitives = ctx.tessellate(std::mem::take(&mut out.shapes), out.pixels_per_point);
    painter.set_textures(&out.textures_delta);
    painter.paint(frame, INK, &primitives, out.pixels_per_point);
    painter.free_textures(&out.textures_delta);
    out.textures_delta.clear();
}
fn input(width: usize, height: usize, time: f64) -> RawInput {
    RawInput {
        screen_rect: Some(Rect::from_min_size(Pos2::ZERO, vec2(width as f32, height as f32))),
        time: Some(time),
        max_texture_side: Some(4096),
        ..Default::default()
    }
}
fn render(root: &Path, v: &Snapshot) -> Result<Frame, Failure> {
    let ctx = Context::default();
    let assets = Appearance::load(&ctx, root)?;
    assets.language(&ctx, &v.lang);
    let mut frame = Frame::new(1280, 800);
    let mut painter = Painter::default();
    let mut screen = Screen::default();
    for i in 0..2 {
        let mut out = ctx.run_ui(input(frame.width, frame.height, i as f64 / 60.), |ui| {
            screen.draw(ui, v, &assets);
        });
        paint(&ctx, &mut painter, &mut frame, &mut out);
    }
    Ok(frame)
}
pub fn save(root: &Path, v: &Snapshot, path: &Path) -> Result<(), Failure> {
    let frame = render(root, v)?;
    let mut encoder = png::Encoder::new(BufWriter::new(File::create(path)?), 1280, 800);
    encoder.set_depth(png::BitDepth::Eight);
    encoder.set_color(png::ColorType::Rgb);
    let mut writer = encoder.write_header().map_err(|e| Failure::new("io", e, 111))?;
    writer.write_image_data(&frame.rgb()).map_err(|e| Failure::new("io", e, 111))?;
    writer.finish().map_err(|e| Failure::new("io", e, 111))?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{appearance::read_png, demo, options::Options, view};
    use egui::epaint::Shape;
    use mtf_launcher_core::texts::{Texts, languages};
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
    fn collect_text<'a>(shape: &'a Shape, clip: Rect, seen: &mut Vec<(Rect, Rect, &'a str)>) {
        match shape {
            Shape::Text(t) if !t.galley.text().trim().is_empty() => {
                for pair in t.galley.rows.windows(2) {
                    let left = pair[0].text();
                    let right = pair[1].text();
                    if t.galley.text().chars().any(|c| ('\u{2e80}'..='\u{9fff}').contains(&c)) {
                        assert!(
                            !left.ends_with(['「', '『', '【', '〈', '《', '（']),
                            "opening punctuation stranded: {left}"
                        );
                        assert!(
                            !right.starts_with(['、', '。', '」', '』', '】', '〉', '》', '！', '？', '）', '，']),
                            "closing punctuation stranded: {right}"
                        );
                    }
                }
                seen.push((t.visual_bounding_rect(), clip, t.galley.text()))
            }
            Shape::Vec(parts) => {
                for part in parts {
                    collect_text(part, clip, seen);
                }
            }
            _ => (),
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
                    let mut seen = vec![];
                    for clipped in &out.shapes {
                        collect_text(&clipped.shape, clipped.clip_rect.intersect(viewport), &mut seen);
                    }
                    for (index, (bounds, clip, text)) in seen.iter().enumerate() {
                        assert!(
                            clip.expand(1.).contains_rect(*bounds),
                            "{lang}/{state} {w}x{h}: {text:?} {bounds:?} clipped by {clip:?}"
                        );
                        for (other, _, label) in &seen[..index] {
                            assert!(
                                !bounds.shrink(0.5).intersects(other.shrink(0.5)),
                                "{lang}/{state} {w}x{h}: overlap {text:?} / {label:?}"
                            );
                        }
                    }
                    let mut required = vec![v.title.as_str(), v.brand.as_str()];
                    match v.page {
                        "welcome" => required.push(&v.language_label),
                        "copy" => required.extend([v.drop.as_str(), v.file.as_str(), v.folder.as_str()]),
                        "location" => required.push(&v.folder),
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
                        assert!(
                            seen.iter().any(|(_, _, text)| *text == label),
                            "{lang}/{state} {w}x{h}: missing {label:?}"
                        );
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
