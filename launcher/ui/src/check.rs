//! The layout check both programs' tests run on every screen, language and window size: no text cut, no text over
//! another, every expected text on the screen, and line breaks where Chinese and Japanese allow them.
//! doc: docs/dev/reference/launcher.md#the-shared-look
use egui::{Rect, epaint::Shape};

type Seen<'a> = Vec<(Rect, Rect, &'a str)>;

fn collect<'a>(shape: &'a Shape, clip: Rect, seen: &mut Seen<'a>) {
    match shape {
        Shape::Text(t) if !t.galley.text().trim().is_empty() => {
            for pair in t.galley.rows.windows(2) {
                let left = pair[0].text();
                let right = pair[1].text();
                if t.galley.text().chars().any(|c| ('\u{2e80}'..='\u{9fff}').contains(&c)) {
                    assert!(!left.ends_with(crate::controls::OPENING), "opening punctuation stranded: {left}");
                    assert!(
                        !right.starts_with(['、', '。', '」', '』', '】', '〉', '》', '！', '？', '）', '，']),
                        "closing punctuation stranded: {right}"
                    );
                }
            }
            seen.push((t.visual_bounding_rect(), clip, t.galley.text()))
        }
        Shape::Vec(parts) => parts.iter().for_each(|part| collect(part, clip, seen)),
        _ => (),
    }
}

/// Checks one frame drawn in `viewport`; `scrolls`: texts cut by the bottom of a scrolling list are allowed.
/// Returns the texts seen.
pub fn layout<'a>(name: &str, out: &'a egui::FullOutput, viewport: Rect, scrolls: bool) -> Vec<&'a str> {
    let mut seen = vec![];
    for clipped in &out.shapes {
        collect(&clipped.shape, clipped.clip_rect.intersect(viewport), &mut seen);
    }
    for (index, (bounds, clip, text)) in seen.iter().enumerate() {
        let width_fits = clip.left() - 1. <= bounds.left() && bounds.right() <= clip.right() + 1.;
        let fits = if scrolls { width_fits } else { clip.expand(1.).contains_rect(*bounds) };
        assert!(fits, "{name}: {text:?} {bounds:?} clipped by {clip:?}");
        let visible = bounds.intersect(*clip);
        for (other, other_clip, label) in &seen[..index] {
            let both = visible.shrink(0.5).intersect(other.intersect(*other_clip).shrink(0.5));
            assert!(!both.is_positive(), "{name}: overlap {text:?} / {label:?}");
        }
    }
    seen.into_iter().map(|(_, _, text)| text).collect()
}
