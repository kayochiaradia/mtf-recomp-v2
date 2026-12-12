//! The window's painter without a GPU: egui's tessellated triangles rasterised on the CPU into opaque 0RGB pixels.
//!
//! egui hands over premultiplied sRGB colours and expects them multiplied and blended in that gamma space (its OpenGL
//! painter does the same), so every operation here works on 8-bit gamma values. Coverage follows the top-left rule on
//! a 1/256 pixel grid, so two triangles that share an edge never paint its pixels twice; egui's own one-pixel
//! feathering gives the edges their anti-aliasing. Only integer and f32 operations without fused multiply-add are used,
//! so one build on one machine always produces the same bytes (the reference pictures rely on it).
//! doc: docs/dev/reference/setup-program.md#the-window

use egui::{
    ClippedPrimitive, Color32, Pos2, TextureFilter, TextureId, TexturesDelta,
    epaint::{ImageData, ImageDelta, Mesh, Primitive, Vertex},
};
use std::collections::HashMap;

/// Subpixel precision of the coverage test: 8 bits, 1/256 of a pixel.
const SUB: i64 = 256;

/// An opaque frame: `width * height` pixels, 0x00RRGGBB each, rows top to bottom.
pub struct Frame {
    pub width: usize,
    pub height: usize,
    pub pixels: Vec<u32>,
}

impl Frame {
    pub fn new(width: usize, height: usize) -> Self {
        Self { width, height, pixels: vec![0; width * height] }
    }
    pub fn resize(&mut self, width: usize, height: usize) {
        self.width = width;
        self.height = height;
        self.pixels.clear();
        self.pixels.resize(width * height, 0);
    }
    /// The pixels as straight RGB bytes (the pictures' format).
    pub fn rgb(&self) -> Vec<u8> {
        self.pixels.iter().flat_map(|p| [(p >> 16) as u8, (p >> 8) as u8, *p as u8]).collect()
    }
}

struct Texture {
    width: usize,
    height: usize,
    texels: Vec<[u8; 4]>,
    linear: bool,
}

/// The textures egui uploaded (its font atlas and our images) and the drawing of its meshes.
#[derive(Default)]
pub struct Painter {
    textures: HashMap<TextureId, Texture>,
}

impl Painter {
    /// Applies the frame's new and changed textures; call before `paint`.
    pub fn set_textures(&mut self, delta: &TexturesDelta) {
        for (id, patches) in &delta.set {
            for patch in patches {
                self.set(*id, patch);
            }
        }
    }
    /// Forgets the textures egui no longer needs; call after `paint`.
    pub fn free_textures(&mut self, delta: &TexturesDelta) {
        for id in &delta.free {
            self.textures.remove(id);
        }
    }
    fn set(&mut self, id: TextureId, delta: &ImageDelta) {
        let ImageData::Color(image) = &delta.image;
        let [w, h] = image.resolution();
        let linear = delta.options.magnification == TextureFilter::Linear;
        let texels = image.pixels().iter().map(|c| c.to_array());
        match delta.pos {
            None => {
                self.textures.insert(id, Texture { width: w, height: h, texels: texels.collect(), linear });
            }
            Some([x, y]) => {
                let Some(t) = self.textures.get_mut(&id) else { return };
                t.linear = linear;
                for (i, texel) in texels.enumerate() {
                    let (tx, ty) = (x + i % w, y + i / w);
                    if tx < t.width && ty < t.height {
                        t.texels[ty * t.width + tx] = texel;
                    }
                }
            }
        }
    }

    /// Paints the primitives over `background` at `pixels_per_point`.
    pub fn paint(&self, frame: &mut Frame, background: Color32, primitives: &[ClippedPrimitive], ppp: f32) {
        frame.pixels.fill(pack(background));
        for p in primitives {
            let clip = Clip::new(p.clip_rect, ppp, frame);
            if clip.empty() {
                continue;
            }
            match &p.primitive {
                Primitive::Mesh(mesh) => self.mesh(frame, mesh, &clip, ppp),
                Primitive::Clear(rect) => {
                    let r = Clip::new(*rect, ppp, frame).and(&clip);
                    if r.empty() {
                        continue;
                    }
                    for y in r.y0..r.y1 {
                        frame.pixels[y * frame.width + r.x0..y * frame.width + r.x1].fill(0);
                    }
                }
                Primitive::Callback(_) => (),
            }
        }
    }

    fn mesh(&self, frame: &mut Frame, mesh: &Mesh, clip: &Clip, ppp: f32) {
        let texture = self.textures.get(&mesh.texture_id);
        for tri in mesh.indices.chunks_exact(3) {
            let v = |i: u32| mesh.vertices.get(i as usize);
            let (Some(a), Some(b), Some(c)) = (v(tri[0]), v(tri[1]), v(tri[2])) else { continue };
            // A solid shape samples the white texel at (0, 0) of the font atlas: skip the texture.
            let solid =
                mesh.texture_id == TextureId::Managed(0) && [a, b, c].iter().all(|v| v.uv == egui::epaint::WHITE_UV);
            triangle(frame, clip, ppp, [a, b, c], if solid { None } else { texture });
        }
    }
}

/// The clip rectangle in whole pixels, inside the frame.
struct Clip {
    x0: usize,
    y0: usize,
    x1: usize,
    y1: usize,
}

impl Clip {
    fn new(r: egui::Rect, ppp: f32, frame: &Frame) -> Self {
        let px = |v: f32, max: usize| ((v * ppp).round().max(0.) as usize).min(max);
        Self {
            x0: px(r.min.x, frame.width),
            y0: px(r.min.y, frame.height),
            x1: px(r.max.x, frame.width),
            y1: px(r.max.y, frame.height),
        }
    }
    fn and(&self, o: &Clip) -> Self {
        Self { x0: self.x0.max(o.x0), y0: self.y0.max(o.y0), x1: self.x1.min(o.x1), y1: self.y1.min(o.y1) }
    }
    fn empty(&self) -> bool {
        self.x0 >= self.x1 || self.y0 >= self.y1
    }
}

fn pack(c: Color32) -> u32 {
    let [r, g, b, _] = c.to_array();
    (u32::from(r) << 16) | (u32::from(g) << 8) | u32::from(b)
}

/// x * y / 255, rounded, for 8-bit values.
#[inline]
fn mul(x: u32, y: u32) -> u32 {
    let t = x * y + 128;
    (t + (t >> 8)) >> 8
}

/// A premultiplied source over an opaque destination.
#[inline]
fn over(dst: u32, [r, g, b, a]: [u32; 4]) -> u32 {
    let k = 255 - a;
    let ch = |shift: u32, s: u32| (s + mul((dst >> shift) & 0xff, k)).min(255) << shift;
    ch(16, r) | ch(8, g) | ch(0, b)
}

/// One plane equation `value = base + dx * x + dy * y` over pixel centres.
#[derive(Clone, Copy)]
struct Plane {
    base: f32,
    dx: f32,
    dy: f32,
}

impl Plane {
    fn new(p: [[f32; 2]; 3], v: [f32; 3], inv_area: f32) -> Self {
        let [[x0, y0], [x1, y1], [x2, y2]] = p;
        let dx = ((v[1] - v[0]) * (y2 - y0) - (v[2] - v[0]) * (y1 - y0)) * inv_area;
        let dy = ((v[2] - v[0]) * (x1 - x0) - (v[1] - v[0]) * (x2 - x0)) * inv_area;
        Self { base: v[0] - dx * x0 - dy * y0, dx, dy }
    }
    #[inline]
    fn at(&self, x: f32, y: f32) -> f32 {
        self.base + self.dx * x + self.dy * y
    }
}

/// One edge's function on the 1/256 grid: `a * x + b * y + c`, at least 0 inside (with the top-left bias).
struct Edge {
    a: i64,
    b: i64,
    c: i64,
}

impl Edge {
    fn new(p: [i64; 2], q: [i64; 2]) -> Self {
        let (dx, dy) = (q[0] - p[0], q[1] - p[1]);
        // y grows downwards: with the triangle turned so that its area is positive, a top edge runs to the right and a
        // left edge upwards. Points exactly on any other edge belong to the neighbouring triangle.
        let top_left = (dy == 0 && dx > 0) || dy < 0;
        let (a, b) = (-dy, dx);
        Self { a, b, c: -(a * p[0] + b * p[1]) - i64::from(!top_left) }
    }
    /// The columns `[lo, hi)` of row `y` whose centres pass this edge.
    fn span(&self, y: i64) -> (i64, i64) {
        let step = self.a * SUB;
        let start = self.a * (SUB / 2) + self.b * (y * SUB + SUB / 2) + self.c;
        match step.cmp(&0) {
            std::cmp::Ordering::Equal if start >= 0 => (i64::MIN, i64::MAX),
            std::cmp::Ordering::Equal => (0, 0),
            std::cmp::Ordering::Greater => (-((start).div_euclid(step)), i64::MAX),
            std::cmp::Ordering::Less => (i64::MIN, start.div_euclid(-step) + 1),
        }
    }
}

fn triangle(frame: &mut Frame, clip: &Clip, ppp: f32, v: [&Vertex; 3], texture: Option<&Texture>) {
    let fp = |p: Pos2| [(p.x * ppp * SUB as f32).round() as i64, (p.y * ppp * SUB as f32).round() as i64];
    let mut q = [fp(v[0].pos), fp(v[1].pos), fp(v[2].pos)];
    let mut v = v;
    let area = (q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) - (q[1][1] - q[0][1]) * (q[2][0] - q[0][0]);
    if area == 0 {
        return;
    }
    if area < 0 {
        q.swap(1, 2);
        v.swap(1, 2);
    }
    let edges = [Edge::new(q[0], q[1]), Edge::new(q[1], q[2]), Edge::new(q[2], q[0])];
    let lo = |i: usize| q.iter().map(|p| p[i]).min().unwrap_or(0).div_euclid(SUB);
    let hi = |i: usize| q.iter().map(|p| p[i]).max().unwrap_or(0).div_euclid(SUB) + 1;
    let (x0, x1) = (lo(0).max(clip.x0 as i64), hi(0).min(clip.x1 as i64));
    let (y0, y1) = (lo(1).max(clip.y0 as i64), hi(1).min(clip.y1 as i64));
    if x0 >= x1 || y0 >= y1 {
        return;
    }
    let colors = [v[0].color.to_array(), v[1].color.to_array(), v[2].color.to_array()];
    let flat = colors[0] == colors[1] && colors[1] == colors[2];
    // Attribute planes in pixel coordinates (pixel centres at +0.5).
    let pts = [0, 1, 2].map(|i| [v[i].pos.x * ppp, v[i].pos.y * ppp]);
    let area_f = (pts[1][0] - pts[0][0]) * (pts[2][1] - pts[0][1]) - (pts[1][1] - pts[0][1]) * (pts[2][0] - pts[0][0]);
    if area_f == 0. {
        return;
    }
    let inv = 1. / area_f;
    let channel = |k: usize| Plane::new(pts, [0, 1, 2].map(|i| f32::from(colors[i][k])), inv);
    let rgba = [channel(0), channel(1), channel(2), channel(3)];
    let uv = texture.map(|t| {
        let u = Plane::new(pts, [0, 1, 2].map(|i| v[i].uv.x * t.width as f32), inv);
        let w = Plane::new(pts, [0, 1, 2].map(|i| v[i].uv.y * t.height as f32), inv);
        (u, w)
    });
    let constant = colors[0].map(u32::from);
    // The texel offset when the texture is drawn at exactly one texel per pixel, on whole texels.
    let aligned = uv.and_then(|(u, w)| {
        let whole = |v: f32| (v - v.round()).abs() < 1e-3;
        let near = |v: f32, to: f32| (v - to).abs() < 1e-4;
        let one = near(u.dx, 1.) && near(u.dy, 0.) && near(w.dx, 0.) && near(w.dy, 1.);
        let (ox, oy) = (u.base, w.base);
        (one && whole(ox) && whole(oy)).then(|| (ox.round() as i64, oy.round() as i64))
    });
    for y in y0..y1 {
        let (mut a, mut b) = (x0, x1);
        for e in &edges {
            let (l, h) = e.span(y);
            a = a.max(l);
            b = b.min(h);
        }
        if a >= b {
            continue;
        }
        let row = &mut frame.pixels[y as usize * frame.width..][a as usize..b as usize];
        let cy = y as f32 + 0.5;
        match (texture, uv) {
            (None, _) if flat && constant[3] == 255 => row.fill(pack(v[0].color)),
            (None, _) if flat => row.iter_mut().for_each(|p| *p = over(*p, constant)),
            (Some(t), Some(_)) if flat && aligned.is_some() => {
                // Texels map one to one onto pixels (egui places glyphs on whole pixels): copy without filtering.
                let (ox, oy) = aligned.unwrap_or((0, 0));
                let ty = (y + oy).clamp(0, t.height as i64 - 1) as usize;
                let line = &t.texels[ty * t.width..(ty + 1) * t.width];
                for (i, p) in row.iter_mut().enumerate() {
                    let tx = (a + i as i64 + ox).clamp(0, t.width as i64 - 1) as usize;
                    let texel = line[tx];
                    if texel[3] != 0 {
                        *p = over(*p, [0, 1, 2, 3].map(|k| mul(u32::from(texel[k]), constant[k])));
                    }
                }
            }
            (Some(t), Some((u, w))) => {
                for (i, p) in row.iter_mut().enumerate() {
                    let cx = (a + i as i64) as f32 + 0.5;
                    let texel = t.sample(u.at(cx, cy), w.at(cx, cy));
                    let color = if flat { constant } else { rgba.map(|c| channel_at(&c, cx, cy)) };
                    *p = over(*p, [0, 1, 2, 3].map(|k| mul(texel[k], color[k])));
                }
            }
            _ => {
                for (i, p) in row.iter_mut().enumerate() {
                    let cx = (a + i as i64) as f32 + 0.5;
                    *p = over(*p, rgba.map(|c| channel_at(&c, cx, cy)));
                }
            }
        }
    }
}

#[inline]
fn channel_at(p: &Plane, x: f32, y: f32) -> u32 {
    p.at(x, y).round().clamp(0., 255.) as u32
}

impl Texture {
    /// The premultiplied texel at texel coordinates (u, v), bilinear or nearest by the texture's filter, clamped to
    /// the edge.
    fn sample(&self, u: f32, v: f32) -> [u32; 4] {
        let at = |x: i64, y: i64| {
            let x = x.clamp(0, self.width as i64 - 1) as usize;
            let y = y.clamp(0, self.height as i64 - 1) as usize;
            self.texels[y * self.width + x].map(u32::from)
        };
        if !self.linear {
            return at(u.floor() as i64, v.floor() as i64);
        }
        let (fu, fv) = (u - 0.5, v - 0.5);
        let (x, y) = (fu.floor(), fv.floor());
        let (tx, ty) = (fu - x, fv - y);
        let (x, y) = (x as i64, y as i64);
        let [p00, p10, p01, p11] = [at(x, y), at(x + 1, y), at(x, y + 1), at(x + 1, y + 1)];
        [0, 1, 2, 3].map(|k| {
            let top = p00[k] as f32 + (p10[k] as f32 - p00[k] as f32) * tx;
            let bottom = p01[k] as f32 + (p11[k] as f32 - p01[k] as f32) * tx;
            (top + (bottom - top) * ty).round() as u32
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use egui::{Rect, epaint::Mesh, pos2};

    fn paint(mesh: Mesh, w: usize, h: usize) -> Frame {
        let mut f = Frame::new(w, h);
        let prim = ClippedPrimitive { clip_rect: Rect::EVERYTHING, primitive: Primitive::Mesh(mesh) };
        Painter::default().paint(&mut f, Color32::BLACK, &[prim], 1.);
        f
    }

    #[test]
    fn two_triangles_of_a_square_paint_each_pixel_once() {
        let mut m = Mesh::default();
        m.add_colored_rect(Rect::from_min_max(pos2(1., 1.), pos2(7., 5.)), Color32::from_white_alpha(128));
        let f = paint(m, 8, 6);
        let inside: Vec<_> = f.pixels.iter().filter(|p| **p != 0).collect();
        assert_eq!(inside.len(), 6 * 4);
        assert!(inside.iter().all(|p| **p == 0x808080), "the diagonal was blended twice: {inside:x?}");
    }

    #[test]
    fn shared_edges_of_a_fan_leave_no_gap() {
        let mut m = Mesh::default();
        let c = pos2(8., 8.);
        for i in 0..12 {
            let at = |k: f32| {
                let t = k / 12. * std::f32::consts::TAU;
                pos2(8. + 7.3 * t.cos(), 8. + 7.3 * t.sin())
            };
            let n = m.vertices.len() as u32;
            m.colored_vertex(c, Color32::WHITE);
            m.colored_vertex(at(i as f32), Color32::WHITE);
            m.colored_vertex(at(i as f32 + 1.), Color32::WHITE);
            m.add_triangle(n, n + 1, n + 2);
        }
        let f = paint(m, 16, 16);
        // Every pixel within 6 px of the centre is covered exactly once (white, never blended twice or skipped).
        for y in 0..16 {
            for x in 0..16 {
                let d = ((x as f32 + 0.5 - 8.).powi(2) + (y as f32 + 0.5 - 8.).powi(2)).sqrt();
                if d < 6. {
                    assert_eq!(f.pixels[y * 16 + x], 0xffffff, "({x}, {y})");
                }
            }
        }
    }

    #[test]
    fn premultiplied_colours_blend_over_the_background() {
        assert_eq!(over(0x000000, [128, 0, 0, 128]), 0x800000);
        assert_eq!(over(0xffffff, [0, 0, 0, 0]), 0xffffff);
        assert_eq!(over(0xffffff, [0, 0, 0, 255]), 0x000000);
        assert_eq!(over(0x204060, [100, 100, 100, 128]), (100 + 16) << 16 | (100 + 32) << 8 | (100 + 48));
    }
}
