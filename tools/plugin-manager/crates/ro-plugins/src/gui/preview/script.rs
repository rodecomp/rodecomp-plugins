//! Declarative preview scripts. No arbitrary commands, filenames or executable code cross into the game.
use super::Camera;
use toml_edit::{DocumentMut, Table};

pub(super) struct Script {
    pub name: String,
    pub landscape: Vec<String>,
    pub camera: Camera,
    pub limits: (u32, u32),
    pub playback: String,
    pub timeline: String,
}

fn integer(t: &Table, key: &str, low: u32, high: u32) -> Result<u32, String> {
    t.get(key).and_then(|v| v.as_integer()).and_then(|v| u32::try_from(v).ok())
        .filter(|v| (low..=high).contains(v)).ok_or_else(|| format!("{key}: expected {low}..{high}"))
}

fn keys(t: &Table, allowed: &[&str]) -> Result<(), String> {
    for (key, _) in t.iter() {
        if !allowed.contains(&key) { return Err(format!("Unknown scene property: {key}")); }
    }
    Ok(())
}

impl Script {
    pub(super) fn builtin(name: &str) -> Result<Self, String> {
        let catalog: DocumentMut = include_str!("../../../../../../../previews/scenes.toml").parse().map_err(|e: toml_edit::TomlError| e.to_string())?;
        let table = catalog.get(name).and_then(|v| v.as_table()).ok_or_else(|| t!("preview.unknown_scene", scene = name))?;
        Self::parse(name, table, false)
    }

    pub(super) fn custom(text: &str) -> Result<Self, String> {
        if text.len() > 16384 { return Err("Scene script exceeds 16 KiB".into()); }
        let document = text.parse::<DocumentMut>().map_err(|e| e.to_string())?;
        Self::parse("custom", document.as_table(), true)
    }

    fn parse(name: &str, t: &Table, custom: bool) -> Result<Self, String> {
        keys(t, &["map", "x", "y", "rotation", "distance", "tilt", "hud", "playback", "min_distance", "max_distance", "steps"])?;
        let map = t.get("map").and_then(|v| v.as_str()).ok_or("Missing map")?;
        let lab = matches!(map, "ro_lab" | "ro_lab_grass" | "ro_lab_water" | "ro_lab_torch");
        if custom && !lab { return Err("Select ro_lab, ro_lab_grass, ro_lab_water or ro_lab_torch".into()); }
        let cell_max = if lab { 38 } else { 1023 };
        let landscape = vec![map.to_owned(), integer(t, "x", 1, cell_max)?.to_string(), integer(t, "y", 1, cell_max)?.to_string()];
        let lo = integer(t, "min_distance", 100, 800)?;
        let hi = integer(t, "max_distance", lo, 800)?;
        let camera = Camera { yaw: integer(t, "rotation", 0, 359)?, distance: integer(t, "distance", lo, hi)?,
            tilt: integer(t, "tilt", 10, 89)?, hud: t.get("hud").and_then(|v| v.as_bool()).ok_or("Expected boolean hud")? };
        let playback = t.get("playback").and_then(|v| v.as_str()).filter(|v| matches!(*v, "paused" | "play" | "loop"))
            .ok_or("Expected playback = paused, play or loop")?.to_owned();
        let mut timeline = String::new();
        if let Some(list) = t.get("steps") {
            let steps = list.as_array_of_tables().ok_or("Expected [[steps]]")?;
            if !lab || steps.is_empty() || steps.len() > 32 { return Err("Expected 1–32 developer room steps".into()); }
            let mut spawned = false;
            let mut last = 0;
            for step in steps {
                let at = integer(step, "at_ms", last, 59000)?;
                last = at + 1;
                let (op, a, b, c) = match step.get("action").and_then(|v| v.as_str()) {
                    Some("spawn") if !spawned => {
                        keys(step, &["action", "at_ms", "monster", "x", "y"])?;
                        spawned = true;
                        (1, integer(step, "monster", 1001, 3999)?, integer(step, "x", 2, 37)?, integer(step, "y", 2, 37)?)
                    }
                    Some("attack") if spawned => {
                        keys(step, &["action", "at_ms", "damage", "critical"])?;
                        let critical = step.get("critical").map(|v| v.as_bool().ok_or("Expected boolean critical")).transpose()?.unwrap_or(false);
                        (2, integer(step, "damage", 1, 99999999)?, u32::from(critical), 0)
                    }
                    Some("camera") => {
                        keys(step, &["action", "at_ms", "rotation", "distance", "tilt"])?;
                        (3, integer(step, "rotation", 0, 359)?, integer(step, "distance", lo, hi)?, integer(step, "tilt", 10, 89)?)
                    }
                    _ => return Err("Expected one spawn before attack, or a camera action".into()),
                };
                use std::fmt::Write;
                write!(&mut timeline, "{at},{op},{a},{b},{c};").unwrap();
            }
        }
        Ok(Self { name: name.into(), landscape, camera, limits: (lo, hi), playback, timeline })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn native_scenes_use_valid_map_coordinates_and_ordered_actions() {
        let catalog: DocumentMut = include_str!("../../../../../../../previews/scenes.toml").parse().unwrap();
        for (name, _) in catalog.iter().filter(|(name, _)| *name != "login") {
            Script::builtin(name).unwrap_or_else(|error| panic!("{name}: {error}"));
        }
    }

    #[test]
    fn rejects_invalid_or_unordered_actions() {
        let valid = include_str!("../../../../../../../previews/combat.toml");
        assert!(Script::custom(valid).unwrap().timeline.contains(",2,"));
        for bad in [valid.replace("spawn", "attack"), valid.replace("ro_lab", "../map"), valid.replace("damage = 12486", "damage = 0"), valid.replace("at_ms = 900", "at_ms = 0"), valid.replace("action = \"attack\"", "action = \"exec\"")] {
            assert!(Script::custom(&bad).is_err());
        }
    }
}
