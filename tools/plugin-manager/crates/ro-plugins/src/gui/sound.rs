//! The volume of every preview: one value for the window, kept between runs. Never the game's own volume.

use std::sync::{Mutex, MutexGuard};

use eframe::egui::{self, RichText, Sense, Ui, Vec2};
use egui_phosphor::regular as icon;

use super::theme;

#[derive(Clone, Copy, Debug, PartialEq)]
struct Sound {
    /// Percent, never 0: what Unmute returns to.
    level: u8,
    muted: bool,
    /// The level when the slider was taken: dragging it down to 0 mutes, and Unmute returns here.
    held: u8,
}

static SOUND: Mutex<Sound> = Mutex::new(Sound::new(50));

impl Sound {
    const fn new(level: u8) -> Self { Self { level, muted: false, held: level } }

    fn volume(self) -> u8 { if self.muted { 0 } else { self.level } }

    fn slide(&mut self, to: u8) {
        self.muted = to == 0;
        self.level = if self.muted { self.held } else { to };
    }

    fn parse(text: &str) -> Option<Self> {
        let (level, muted) = text.strip_suffix(" muted").map_or((text, false), |level| (level, true));
        let level = level.parse().ok().filter(|level| (1..=100).contains(level))?;
        Some(Self { muted, ..Self::new(level) })
    }

    fn text(self) -> String { format!("{}{}", self.level, if self.muted { " muted" } else { "" }) }
}

fn sound() -> MutexGuard<'static, Sound> { SOUND.lock().unwrap_or_else(|poisoned| poisoned.into_inner()) }

/// What previews play at now, 0 to 100.
pub(super) fn volume() -> u8 { sound().volume() }

pub(super) fn load(text: &str) {
    if let Some(stored) = Sound::parse(text) { *sound() = stored; }
}

pub(super) fn stored() -> String { sound().text() }

/// A speaker that mutes, and the volume beside it.
pub(super) fn control(ui: &mut Ui) {
    let mut now = *sound();
    let before = now;
    let (glyph, hint) = match now.volume() {
        0 => (icon::SPEAKER_X, t!("preview.unmute")),
        1..50 => (icon::SPEAKER_LOW, t!("preview.mute")),
        _ => (icon::SPEAKER_HIGH, t!("preview.mute")),
    };
    let button = egui::Button::new(RichText::new(glyph).size(18.0).color(if now.muted { theme::MUTED } else { theme::TEXT }))
        .frame_when_inactive(false).min_size(Vec2::splat(34.0));
    if ui.add(button).on_hover_text(hint).clicked() { now.muted = !now.muted; }
    let (rect, _) = ui.allocate_exact_size(Vec2::new(96.0, 34.0), Sense::hover());
    let mut value = f64::from(now.volume());
    // One id wherever the row is drawn, so a drag goes on while the scene under it changes.
    let slider = theme::slider(ui, rect, egui::Id::new("preview volume"), &mut value, 0.0..=100.0, Some(5.0), true);
    if !slider.dragged() || slider.drag_started() { now.held = now.level; }
    if slider.changed() { now.slide(value as u8); }
    slider.on_hover_text(t!("preview.volume", percent = now.volume()));
    if now != before {
        *sound() = now;
        ui.ctx().request_repaint();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unmuting_returns_to_the_level_before_the_slider_was_dragged_to_zero() {
        let mut sound = Sound::new(70);
        for to in [40, 5, 0] { sound.slide(to); }
        assert_eq!(sound.volume(), 0);
        sound.muted = false;
        assert_eq!(sound.volume(), 70);
    }

    #[test]
    fn a_muted_level_survives_a_restart_and_bad_values_are_ignored() {
        let muted = Sound { muted: true, ..Sound::new(35) };
        assert_eq!(Sound::parse(&muted.text()), Some(muted));
        assert_eq!(Sound::parse("80"), Some(Sound::new(80)));
        for bad in ["", "0", "101", "-5", "loud", " muted"] { assert_eq!(Sound::parse(bad), None, "{bad}"); }
    }
}
