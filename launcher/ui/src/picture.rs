//! Draws a screen into pixels with the fonts, layout and painter of a live window, and without one: the documents'
//! pictures and the tests.
//! doc: docs/dev/reference/setup-program.md#approval-pictures
use crate::{
    Error,
    appearance::{Appearance, INK},
    raster::{Frame, Painter},
    system,
};
use egui::{Context, Pos2, RawInput, Rect, Ui, vec2};
use std::{fs::File, io::BufWriter, path::Path};

/// Tessellates and paints one frame's output.
pub fn paint(ctx: &Context, painter: &mut Painter, frame: &mut Frame, out: &mut egui::FullOutput) {
    let primitives = ctx.tessellate(std::mem::take(&mut out.shapes), out.pixels_per_point);
    painter.set_textures(&out.textures_delta);
    painter.paint(frame, INK, &primitives, out.pixels_per_point);
    painter.free_textures(&out.textures_delta);
    out.textures_delta.clear();
}

/// The input of a window of this size with nothing pressed.
pub fn input(width: usize, height: usize, time: f64) -> RawInput {
    RawInput {
        screen_rect: Some(Rect::from_min_size(Pos2::ZERO, vec2(width as f32, height as f32))),
        time: Some(time),
        max_texture_side: Some(4096),
        ..Default::default()
    }
}

/// `draw` in `language`, `width` x `height` at one pixel per point; two passes, as egui settles its layout in the
/// second.
pub fn render(
    root: &Path,
    language: &str,
    (width, height): (usize, usize),
    mut draw: impl FnMut(&mut Ui, &Appearance),
) -> Result<Frame, Error> {
    let ctx = Context::default();
    let assets = Appearance::load(&ctx, root)?;
    assets.language(&ctx, language);
    let mut frame = Frame::new(width, height);
    let mut painter = Painter::default();
    for i in 0..2 {
        let mut out = ctx.run_ui(input(width, height, i as f64 / 60.), |ui| draw(ui, &assets));
        paint(&ctx, &mut painter, &mut frame, &mut out);
    }
    Ok(frame)
}

/// Writes the frame as an RGB PNG.
pub fn save(frame: &Frame, path: &Path) -> Result<(), Error> {
    let file = BufWriter::new(File::create(path).map_err(system)?);
    let mut encoder = png::Encoder::new(file, frame.width as u32, frame.height as u32);
    encoder.set_depth(png::BitDepth::Eight);
    encoder.set_color(png::ColorType::Rgb);
    let mut writer = encoder.write_header().map_err(system)?;
    writer.write_image_data(&frame.rgb()).map_err(system)?;
    writer.finish().map_err(system)
}
