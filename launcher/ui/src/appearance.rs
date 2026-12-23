//! The palette, the packaged fonts and the project's mark, for a window and for a picture without one.
//! doc: docs/dev/reference/launcher.md#the-shared-look
use crate::{Error, system};
use egui::{Color32, Context, FontData, FontDefinitions, FontFamily, TextureHandle, TextureOptions};
use std::{
    env, fs,
    io::{self, BufReader},
    path::{Path, PathBuf},
};

pub const INK: Color32 = Color32::from_rgb(15, 17, 20);
pub const RAIL: Color32 = Color32::from_rgb(24, 29, 35);
pub const PANEL: Color32 = Color32::from_rgb(31, 38, 45);
pub const RULE: Color32 = Color32::from_rgb(59, 70, 80);
pub const TEXT: Color32 = Color32::from_rgb(244, 246, 248);
pub const DIM: Color32 = Color32::from_rgb(165, 177, 188);
pub const BALL: Color32 = Color32::from_rgb(201, 242, 61);
pub const AMBER: Color32 = Color32::from_rgb(255, 196, 90);
pub const ERROR: Color32 = Color32::from_rgb(255, 154, 132);
const FACES: &[(&str, &str)] = &[
    ("standard", "standard.ttf"),
    ("ko", "korean.otf"),
    ("sc", "chinese-simplified.otf"),
    ("tc", "chinese-traditional.otf"),
    ("ext", "chinese-simplified-ext.ttf"),
    ("ellipsis", "ui-ellipsis.ttf"),
];
pub fn read_png(path: &Path) -> io::Result<(png::OutputInfo, Vec<u8>)> {
    let mut reader = png::Decoder::new(BufReader::new(fs::File::open(path)?)).read_info()?;
    let size = reader
        .output_buffer_size()
        .filter(|s| *s <= 64 * 1024 * 1024)
        .ok_or_else(|| io::Error::other("PNG too large"))?;
    let mut bytes = vec![0; size];
    let info = reader.next_frame(&mut bytes)?;
    bytes.truncate(info.buffer_size());
    Ok((info, bytes))
}
pub struct Appearance {
    fonts: FontDefinitions,
    pub logo: TextureHandle,
    pub icon: winit::window::Icon,
}
impl Appearance {
    pub fn load(ctx: &Context, root: &Path) -> Result<Self, Error> {
        ctx.all_styles_mut(|style| style.animation_time = 0.); // a list opens at once, not through a fade
        let font_dir = env::var_os("MTF_FONT_DIR").map(PathBuf::from).unwrap_or_else(|| root.join("fonts"));
        let missing = |path: &Path, e: io::Error| Error::Asset(format!("{} ({e})", path.display()));
        let mut fonts = FontDefinitions::empty();
        for &(key, name) in FACES {
            let path = font_dir.join(name);
            let bytes = fs::read(&path).map_err(|e| missing(&path, e))?;
            fonts.font_data.insert(key.into(), FontData::from_owned(bytes).into());
        }
        let brand = env::var_os("MTF_BRAND_DIR").map(PathBuf::from).unwrap_or_else(|| root.join("brand"));
        let path = brand.join("logo-96.png");
        let (info, rgba) = read_png(&path).map_err(|e| missing(&path, e))?;
        if info.color_type != png::ColorType::Rgba || info.bit_depth != png::BitDepth::Eight {
            return Err(system(path.display()));
        }
        let image = egui::ColorImage::from_rgba_unmultiplied([info.width as usize, info.height as usize], &rgba);
        let icon = winit::window::Icon::from_rgba(rgba, info.width, info.height).map_err(system)?;
        Ok(Self { fonts, logo: ctx.load_texture("MTF Recomp", image, TextureOptions::LINEAR), icon })
    }
    pub fn language(&self, ctx: &Context, code: &str) {
        let primary = include_str!("../../../assets/strings/languages.tsv")
            .lines()
            .filter_map(|l| {
                let mut cells = l.split('\t');
                Some((cells.next()?, cells.nth(1)?))
            })
            .find(|(tag, _)| *tag == code)
            .map_or("standard", |(_, face)| face);
        let mut fonts = self.fonts.clone();
        let mut order = vec![primary.to_owned()];
        // doc: docs/dev/reference/fonts.md#ui-ellipsis
        if primary == "standard" && code != "ja" {
            order.insert(0, "ellipsis".into());
        }
        for &(face, _) in FACES {
            if face != primary && face != "ellipsis" {
                order.push(face.into());
            }
        }
        fonts.families.insert(FontFamily::Proportional, order.clone());
        fonts.families.insert(FontFamily::Monospace, order);
        ctx.set_fonts(fonts);
    }
}
