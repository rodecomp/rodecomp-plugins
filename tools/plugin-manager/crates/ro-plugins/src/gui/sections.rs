//! Section selection is UI state shared by both settings views, never a draft.
use super::{Setting, Ui, Value};
use eframe::egui;

fn has_error<'a>(
    section: &str,
    settings: &[Setting],
    value_of: impl Fn(&str) -> Option<&'a Value> + Copy,
    failed: impl Fn(&Setting) -> bool,
) -> bool {
    settings.iter().any(|s| s.section == section && s.is_shown(value_of) && (s.error.is_some() || failed(s)))
}

pub(super) fn select<'a>(
    ui: &mut Ui,
    plugin: &str,
    settings: &[Setting],
    value_of: impl Fn(&str) -> Option<&'a Value> + Copy,
    failed: impl Fn(&Setting) -> bool,
) -> String {
    let mut names = Vec::new();
    for s in settings {
        if !s.section.is_empty() && !names.contains(&s.section.as_str()) {
            names.push(s.section.as_str());
        }
    }
    let Some(&first) = names.first() else { return String::new() };
    let id = egui::Id::new(("plugin_sections", plugin));
    let mut current = ui.ctx().data_mut(|d| d.get_temp::<String>(id))
        .filter(|s| names.contains(&s.as_str())).unwrap_or_else(|| first.to_owned());
    if names.len() > 1 {
        ui.horizontal_wrapped(|ui| {
            for name in names {
                let key = format!("{plugin}.section.{}", crate::i18n::choice_key(name));
                let label = crate::i18n::plugin_text(&key, name);
                let text = if has_error(name, settings, value_of, &failed) {
                    egui::RichText::new(format!("{} {label}", super::icon::WARNING)).color(super::theme::RED)
                } else {
                    egui::RichText::new(label)
                };
                ui.selectable_value(&mut current, name.to_owned(), text);
            }
        });
        ui.ctx().data_mut(|d| d.insert_temp(id, current.clone()));
    }
    current
}

pub(super) fn includes(section: &str, setting: &Setting) -> bool {
    setting.section.is_empty() || setting.section == section
}

#[cfg(test)]
mod tests {
    use super::*;
    use ro_plugins_core::manifest::Manifest;
    use std::path::Path;

    #[test]
    fn hidden_errors_follow_crowd_mode() {
        let source = include_str!("../../../../../../Plugins/Graphics/SmartEffects/plugin.toml")
            .replace("[settings.CrowdRadius]", "[settings.CrowdRadius]\nvalue = 0");
        let manifest = Manifest::parse(Path::new("SmartEffects.toml"), &source).unwrap();
        let radius = manifest.setting("CrowdRadius").unwrap();
        assert!(radius.error.is_some());
        let saved = |key: &str| manifest.setting(key).map(Setting::current);
        let enabled = Value::Bool(true);
        let draft = |key: &str| if key == "CrowdMode" { Some(&enabled) } else { saved(key) };
        assert!(!has_error("Automatic", &manifest.settings, saved, |_| false));
        assert!(has_error("Automatic", &manifest.settings, draft, |_| false));
        assert!(!has_error("Automatic", &manifest.settings, saved, |s| s.key == "CrowdRadius"));
    }

    #[test]
    fn unrelated_plugin_can_mix_grouped_and_shared_controls() {
        let manifest = Manifest::parse(Path::new("Example.toml"), r#"name = "Example"
category = "Graphics"
version = "1.0.0"
[settings.Shared]
type = "bool"
default = true
[settings.A]
section = "First"
type = "bool"
default = false
[settings.B]
section = "Second"
type = "int"
default = 15
value = "bad"
"#).unwrap();
        let visible = |tab| manifest.settings.iter().filter(|s| includes(tab, s)).map(|s| s.key.as_str()).collect::<Vec<_>>();
        assert_eq!(visible("First"), ["Shared", "A"]);
        assert_eq!(visible("Second"), ["Shared", "B"]);
        assert!(has_error("Second", &manifest.settings, |_| None, |_| false));
        assert!(!has_error("First", &manifest.settings, |_| None, |_| false));
        assert!(has_error("First", &manifest.settings, |_| None, |s| s.key == "A"));
    }

    #[test]
    fn only_compact_ranges_get_sliders() {
        use super::super::integer_slider;
        assert!(integer_slider(-128, 127));
        assert!(integer_slider(1, 4));
        assert!(!integer_slider(0, 256));
        assert!(!integer_slider(1, 1));
        assert!(!integer_slider(i64::MIN, i64::MAX));
        assert!(!integer_slider(i64::MAX - 1, i64::MAX));
    }

    #[test]
    fn integer_slider_drafts_while_dragging_and_commits_on_release() {
        use super::super::{Edit, egui, setting_field};
        use egui::{Event, Modifiers, PointerButton, RawInput, pos2};
        let plugin = Manifest::parse(Path::new("Example.toml"), r#"name = "Example"
category = "Graphics"
version = "1.0.0"
[settings.Strength]
type = "int"
min = 0
max = 100
default = 50
"#).unwrap();
        let setting = plugin.setting("Strength").unwrap();
        let ctx = egui::Context::default();
        let mut value = setting.default.clone();
        let mut frame = |events| {
            let mut edit = Edit::None;
            let input = RawInput {
                screen_rect: Some(egui::Rect::from_min_max(pos2(0., 0.), pos2(720., 140.))),
                events, ..Default::default()
            };
            let mut output = ctx.run_ui(input, |ui| {
                edit = setting_field(ui, &plugin.name, setting, &mut value, true, None);
            });
            output.textures_delta.clear();
            (edit, value.clone())
        };
        let button = |x, pressed| Event::PointerButton {
            pos: pos2(x, 30.), button: PointerButton::Primary, pressed, modifiers: Modifiers::NONE,
        };
        frame(vec![]);
        frame(vec![Event::PointerMoved(pos2(622., 30.)), button(622., true)]);
        let (edit, low) = frame(vec![Event::PointerMoved(pos2(500., 30.))]);
        assert!(matches!(edit, Edit::Draft));
        assert_eq!(low, Value::Int(0));
        let (edit, high) = frame(vec![Event::PointerMoved(pos2(716., 30.))]);
        assert!(matches!(edit, Edit::Draft));
        assert_eq!(high, Value::Int(100));
        assert!(matches!(frame(vec![button(716., false)]).0, Edit::Commit));
    }
}
