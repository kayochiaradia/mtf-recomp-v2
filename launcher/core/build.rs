//! Partition the shared catalogues at build time so each executable embeds only its own text.
use std::{collections::BTreeMap, env, error::Error, fs, path::PathBuf};

fn main() -> Result<(), Box<dyn Error>> {
    let root = PathBuf::from("../../assets/strings");
    let out = PathBuf::from(env::var("OUT_DIR")?);
    println!("cargo:rerun-if-changed=../../assets/strings");
    // the window's rows name their texts: only those are embedded
    println!("cargo:rerun-if-changed=src/rows.rs");
    let rows = fs::read_to_string("src/rows.rs")?;
    let languages = fs::read_to_string(root.join("languages.tsv"))?;
    let mut lookup = String::from("fn setup_file(code: &str) -> &'static str { match code {\n");
    let mut home_lookup = String::from("fn home_file(code: &str) -> &'static str { match code {\n");
    for row in languages.lines().skip(1) {
        let Some(code) = row.split('\t').next() else { continue };
        let texts: BTreeMap<String, String> =
            serde_json::from_str(&fs::read_to_string(root.join(format!("{code}.json")))?)?;
        let mut setup = BTreeMap::new();
        for lang in languages.lines().skip(1) {
            let mut fields = lang.split('\t');
            if let (Some(tag), Some(name)) = (fields.next(), fields.next()) {
                setup.insert(format!("language.{tag}"), name.to_owned());
            }
        }
        let mut launcher = BTreeMap::new();
        let mut home: BTreeMap<String, String> =
            setup.iter().map(|(k, v): (&String, &String)| (k.clone(), v.clone())).collect();
        for (key, value) in texts {
            if key.starts_with("value.") || rows.contains(&format!("{key:?}")) {
                home.insert(key.clone(), value.clone());
            }
            if key == "launcher.title" {
                setup.insert(key.clone(), value.clone());
            }
            if key.starts_with("launcher.setup.") {
                setup.insert(key, value);
            } else if key.starts_with("launcher.") {
                launcher.insert(key, value);
            }
        }
        fs::write(out.join(format!("{code}.json")), serde_json::to_vec(&launcher)?)?;
        fs::write(out.join(format!("setup-{code}.json")), serde_json::to_vec(&setup)?)?;
        fs::write(out.join(format!("home-{code}.json")), serde_json::to_vec(&home)?)?;
        home_lookup
            .push_str(&format!("{code:?} => include_str!(concat!(env!(\"OUT_DIR\"), \"/home-{code}.json\")),\n"));
        lookup.push_str(&format!("{code:?} => include_str!(concat!(env!(\"OUT_DIR\"), \"/setup-{code}.json\")),\n"));
    }
    lookup.push_str("_ => \"{}\" } }\n");
    lookup.push_str(&home_lookup);
    lookup.push_str("_ => \"{}\" } }\n");
    fs::write(out.join("setup.rs"), lookup)?;
    Ok(())
}
