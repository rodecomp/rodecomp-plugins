//! Recorded comparisons only. Conditions describe the workload and measurement method;
//! each pair shares a unit, with no assumption that a larger result is better.

use std::fs::File;
use std::io::Read;

use eframe::egui;
use ro_plugins_core::manifest::Manifest;
use serde_json::Value;

use super::theme;

const MAX_BYTES: usize = 64 * 1024;

#[derive(Default)]
pub(super) struct Benchmark {
    report: Option<Result<Report, String>>,
}

struct Report {
    hardware: String,
    conditions: String,
    rows: Vec<[String; 3]>,
}

impl Report {
    fn load(manifest: &Manifest, source: &str) -> Result<Self, String> {
        let file = File::open(manifest.preview_path(source)?).map_err(|error| error.to_string())?;
        let mut bytes = Vec::new();
        file.take(MAX_BYTES as u64 + 1).read_to_end(&mut bytes).map_err(|error| error.to_string())?;
        Self::parse(&bytes).ok_or_else(|| t!("preview.invalid_benchmark").to_owned())
    }

    fn parse(bytes: &[u8]) -> Option<Self> {
        fn text(value: &Value) -> Option<&str> {
            let text = value.as_str()?.trim();
            (!text.is_empty()).then_some(text)
        }

        if bytes.len() > MAX_BYTES {
            return None;
        }
        let data: Value = serde_json::from_slice(bytes).ok()?;
        let hardware = text(&data["hardware"])?;
        let conditions = text(&data["conditions"])?;
        let measurements = data["measurements"].as_array()?;
        if measurements.is_empty() {
            return None;
        }
        let mut rows = Vec::with_capacity(measurements.len());
        for item in measurements {
            let metric = text(&item["metric"])?;
            let unit = text(&item["unit"])?;
            rows.push([
                format!("{metric} ({unit})"),
                item["before"].as_number()?.to_string(),
                item["after"].as_number()?.to_string(),
            ]);
        }
        Some(Self { hardware: hardware.to_owned(), conditions: conditions.to_owned(), rows })
    }
}

impl Benchmark {
    pub(super) fn show(&mut self, ui: &mut egui::Ui, manifest: &Manifest, source: &str) {
        match self.report.get_or_insert_with(|| Report::load(manifest, source)) {
            Ok(report) => {
                for (title, value) in [(t!("preview.hardware"), &report.hardware), (t!("preview.conditions"), &report.conditions)] {
                    ui.strong(title);
                    ui.label(value);
                }
                egui::ScrollArea::horizontal().show(ui, |ui| {
                    egui::Grid::new(("benchmark", &manifest.path, source)).striped(true).show(ui, |ui| {
                        ui.strong(t!("preview.metric"));
                        ui.strong(t!("preview.before"));
                        ui.strong(t!("preview.after"));
                        ui.end_row();
                        for row in &report.rows {
                            for cell in row {
                                ui.label(cell);
                            }
                            ui.end_row();
                        }
                    });
                });
            }
            Err(error) => {
                ui.colored_label(theme::RED, t!("preview.error", file = source, error = error.as_str()));
                if ui.button(t!("preview.retry")).clicked() {
                    self.report = None;
                    ui.ctx().request_repaint();
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn report() -> Value {
        json!({
            "hardware": "test device", "conditions": "test workload",
            "measurements": [{"metric": "time", "unit": "ms", "before": 0, "after": 0.125}]
        })
    }

    #[test]
    fn preserves_units_zero_and_fractional_measurements_at_size_limit() {
        let mut bytes = serde_json::to_vec(&report()).unwrap();
        bytes.resize(MAX_BYTES, b' ');
        let parsed = Report::parse(&bytes).unwrap();
        assert_eq!(parsed.rows[0], ["time (ms)", "0", "0.125"]);
        bytes.push(b' ');
        assert!(Report::parse(&bytes).is_none());
    }

    #[test]
    fn rejects_missing_context_and_incomplete_comparisons() {
        for field in ["hardware", "conditions"] {
            let mut data = report();
            data[field] = json!("  ");
            assert!(Report::parse(&serde_json::to_vec(&data).unwrap()).is_none());
        }
        for (field, invalid) in [("metric", json!(null)), ("unit", json!(" ")), ("before", json!("0")), ("after", json!(null))] {
            let mut data = report();
            let mut row = data["measurements"][0].clone();
            row[field] = invalid;
            data["measurements"].as_array_mut().unwrap().push(row);
            assert!(Report::parse(&serde_json::to_vec(&data).unwrap()).is_none());
        }
        let mut data = report();
        data["measurements"] = json!([]);
        assert!(Report::parse(&serde_json::to_vec(&data).unwrap()).is_none());
    }
}
