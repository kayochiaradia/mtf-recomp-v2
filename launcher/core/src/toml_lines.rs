//! `settings.toml` as lines: the subset of TOML the runtime reads (`docs/dev/reference/settings.md#the-file-format`),
//! changed in place, so comments, unknown keys and tables stay as the player or a later version wrote them.
//! doc: docs/dev/reference/launcher.md#the-settings

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Value {
    Bool(bool),
    Int(i64),
    Text(String),
}

impl Value {
    fn text(&self) -> String {
        match self {
            Value::Bool(b) => b.to_string(),
            Value::Int(n) => n.to_string(),
            Value::Text(s) => quoted(s),
        }
    }
}

fn quoted(s: &str) -> String {
    let mut out = String::from("\"");
    for c in s.chars() {
        match c {
            '"' | '\\' => out.extend(['\\', c]),
            c if c.is_control() => out.push_str(&format!("\\u{:04X}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

struct Line {
    raw: String,
    /// The setting a top-level line gives, when it is in the subset.
    entry: Option<(String, Value)>,
}

/// The file's lines. Only those before the first `[table]` hold settings.
pub struct Document {
    top: Vec<Line>,
    rest: Vec<String>,
}

impl Document {
    pub fn parse(text: &str) -> Document {
        let mut doc = Document { top: vec![], rest: vec![] };
        for raw in text.trim_start_matches('\u{feff}').lines() {
            if !doc.rest.is_empty() || raw.trim_start().starts_with('[') {
                doc.rest.push(raw.into());
            } else {
                doc.top.push(Line { raw: raw.into(), entry: entry(raw) });
            }
        }
        doc
    }

    /// The settings in the file's order (of a key given twice, the later counts).
    pub fn entries(&self) -> impl Iterator<Item = (&str, &Value)> {
        self.top.iter().filter_map(|l| l.entry.as_ref()).map(|(k, v)| (k.as_str(), v))
    }

    pub fn set(&mut self, key: &str, value: &Value) {
        let is = |l: &Line| l.entry.as_ref().is_some_and(|(k, _)| k == key);
        if self.top.iter().rev().find(|l| is(l)).and_then(|l| l.entry.as_ref()).is_some_and(|(_, v)| v == value) {
            return; // already so: the line keeps its comment
        }
        let line = Line { raw: format!("{key} = {}", value.text()), entry: Some((key.into(), value.clone())) };
        let end = self.top.iter().rposition(|l| !l.raw.trim().is_empty()).map_or(0, |i| i + 1);
        let at = self.top.iter().position(is);
        self.top.retain(|l| !is(l));
        self.top.insert(at.unwrap_or(end).min(self.top.len()), line);
    }

    pub fn remove(&mut self, key: &str) {
        self.top.retain(|l| l.entry.as_ref().is_none_or(|(k, _)| k != key));
    }

    pub fn text(&self) -> String {
        self.top.iter().map(|l| &l.raw).chain(&self.rest).flat_map(|l| [l.as_str(), "\n"]).collect()
    }
}

/// `key = value  # comment` of the subset; None for anything else (it is kept as written).
fn entry(raw: &str) -> Option<(String, Value)> {
    let line = raw.trim();
    let (key, rest) = if line.starts_with(['"', '\'']) {
        string(line)?
    } else {
        let end = line.find(|c: char| !(c.is_ascii_alphanumeric() || c == '-' || c == '_')).unwrap_or(line.len());
        (line[..end].to_string(), &line[end..])
    };
    let value = rest.trim_start().strip_prefix('=')?.trim_start();
    let (value, after) = if value.starts_with(['"', '\'']) {
        let (s, after) = string(value)?;
        (Value::Text(s), after)
    } else {
        let end = value.find(|c: char| c == '#' || c.is_whitespace()).unwrap_or(value.len());
        let word = &value[..end];
        let value_of = match word {
            "true" => Value::Bool(true),
            "false" => Value::Bool(false),
            n => Value::Int(n.replace('_', "").parse().ok()?),
        };
        (value_of, &value[end..])
    };
    let after = after.trim_start();
    (!key.is_empty() && (after.is_empty() || after.starts_with('#'))).then_some((key, value))
}

/// The basic or literal string `s` starts with, and what follows it.
fn string(s: &str) -> Option<(String, &str)> {
    let quote = s.chars().next()?;
    let mut out = String::new();
    let mut chars = s.char_indices().skip(1);
    while let Some((i, c)) = chars.next() {
        match c {
            c if c == quote => return Some((out, &s[i + 1..])),
            '\\' if quote == '"' => out.push(match chars.next()?.1 {
                'b' => '\u{8}',
                't' => '\t',
                'n' => '\n',
                'f' => '\u{c}',
                'r' => '\r',
                e @ ('"' | '\\') => e,
                e @ ('u' | 'U') => {
                    let digits: String = chars.by_ref().take(if e == 'u' { 4 } else { 8 }).map(|(_, c)| c).collect();
                    char::from_u32(u32::from_str_radix(&digits, 16).ok()?)?
                }
                _ => return None,
            }),
            c => out.push(c),
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_runtimes_subset_is_read() {
        let doc = Document::parse(
            "\u{feff}a = true # yes\r\n\"b c\" = -1_000\nd = \"x \\\"y\\\" \\u00E9\"\ne='c:\\d'\nf = 1.5\ng = 3 4\n= 1\n",
        );
        let all: Vec<_> = doc.entries().map(|(k, v)| (k.to_string(), v.clone())).collect();
        let text = |s: &str| Value::Text(s.into());
        assert_eq!(
            all,
            [
                ("a".into(), Value::Bool(true)),
                ("b c".into(), Value::Int(-1000)),
                ("d".into(), text("x \"y\" é")),
                ("e".into(), text("c:\\d")),
            ]
        );
    }

    #[test]
    fn a_change_touches_its_own_line_only() {
        let mut doc = Document::parse("a = 1 # one\nx = 1.5\na = 2\n\n[t]\na = 9\n");
        doc.set("a", &Value::Int(3));
        doc.set("new", &Value::Text("q\"\\".into()));
        assert_eq!(doc.text(), "a = 3\nx = 1.5\nnew = \"q\\\"\\\\\"\n\n[t]\na = 9\n");
        assert_eq!(Document::parse(&doc.text()).entries().last(), Some(("new", &Value::Text("q\"\\".into()))));
        doc.remove("a");
        assert_eq!(doc.text(), "x = 1.5\nnew = \"q\\\"\\\\\"\n\n[t]\na = 9\n");
        let mut same = Document::parse("a = 1 # one\n");
        same.set("a", &Value::Int(1));
        assert_eq!(same.text(), "a = 1 # one\n");
    }
}
