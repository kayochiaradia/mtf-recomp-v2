//! Version 1 JSON Lines from the preparation runner.
//! doc: docs/dev/reference/setup-events.md#the-events

use serde::Deserialize;
use serde_json::Value;

#[derive(Debug, Clone, Deserialize, PartialEq)]
pub struct Step {
    pub id: String,
    pub weight: f64,
    pub run: bool,
}

#[derive(Debug, Clone, Deserialize, PartialEq)]
pub struct File {
    pub name: String,
    pub bytes: u64,
}

#[derive(Debug, Clone, Deserialize, PartialEq)]
pub struct License {
    pub engine: String,
    pub vendor: String,
    pub license: String,
    pub license_url: String,
    pub files: Vec<File>,
    pub total_bytes: u64,
    pub commit: String,
    pub license_sha256: String,
}

#[derive(Debug, Clone, Deserialize, PartialEq)]
#[serde(tag = "type", rename_all = "lowercase")]
pub enum Event {
    Start {
        log: String,
    },
    Plan {
        steps: Vec<Step>,
        weight: f64,
    },
    Copy {
        path: String,
    },
    Space {
        needed: u64,
        free: u64,
    },
    Step {
        step: String,
        state: String,
    },
    Progress {
        step: String,
        overall: f64,
        fraction: f64,
        done: Option<u64>,
        total: Option<u64>,
        unit: Option<String>,
        #[serde(default)]
        heartbeat: bool,
    },
    Warning {
        code: String,
        fields: Value,
    },
    Error {
        code: String,
        step: String,
        text: String,
        #[serde(default)]
        log: String,
    },
    Done {
        result: String,
        exit: i32,
    },
    #[serde(skip)]
    License(License),
    #[serde(other)]
    Unknown,
}

#[derive(Debug, PartialEq)]
pub enum Line {
    Noise,
    Event(Event),
}

pub fn decode(bytes: &[u8]) -> Result<Line, &'static str> {
    let Ok(value) = serde_json::from_slice::<Value>(bytes) else { return Ok(Line::Noise) };
    if value.get("type").is_none() {
        return Ok(Line::Noise);
    }
    if value["v"].as_u64() != Some(1) {
        return Err("version");
    }
    let event = serde_json::from_value(value).map_err(|_| "protocol")?;
    if let Event::Warning { code, fields } = &event
        && code == "vendor-license"
    {
        let license = serde_json::from_value(fields.clone()).map_err(|_| "protocol")?;
        return Ok(Line::Event(Event::License(license)));
    }
    Ok(Line::Event(event))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn extensions_noise_and_incompatible_events() {
        assert_eq!(decode(b"compiler chatter"), Ok(Line::Noise));
        assert_eq!(decode(br#"{"v":1,"type":"future","extra":9}"#), Ok(Line::Event(Event::Unknown)));
        assert_eq!(decode(br#"{"v":2,"type":"future"}"#), Err("version"));
        assert_eq!(decode(br#"{"v":1,"type":"progress"}"#), Err("protocol"));
        assert_eq!(
            decode(br#"{"v":1,"type":"done","result":"current","exit":0,"new":1}"#),
            Ok(Line::Event(Event::Done { result: "current".into(), exit: 0 }))
        );
    }
}
