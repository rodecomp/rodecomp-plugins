//! The developer login preview. The manager owns the STATIC; the client creates its game window inside it.
//! No window search outside that container, and no process selected by name.

mod gestures;
mod script;
use std::collections::{BTreeMap, BTreeSet};
use ro_plugins_core::settings::{self, Value};
use script::Script;
type Drafts = BTreeMap<(String, String), Value>;
use std::fs;
use std::io::{self, Read, Write};
use windows_sys::Win32::System::Pipes::PeekNamedPipe;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::os::windows::process::CommandExt;
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::ptr::{null, null_mut};
use std::time::{Duration, Instant};

use eframe::egui;
use windows_sys::Win32::Foundation::{HWND, RECT};
use windows_sys::Win32::Graphics::Gdi::{CombineRgn, CreateRectRgn, DeleteObject, RGN_DIFF, SetWindowRgn};
use windows_sys::Win32::System::JobObjects::{
    AssignProcessToJobObject, CreateJobObjectW, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, JOBOBJECT_EXTENDED_LIMIT_INFORMATION,
    JobObjectExtendedLimitInformation, SetInformationJobObject,
};
use windows_sys::Win32::System::SystemServices::SS_BLACKRECT;
use windows_sys::Win32::System::SystemInformation::{GlobalMemoryStatusEx, MEMORYSTATUSEX};
use windows_sys::Win32::System::Threading::{
    BELOW_NORMAL_PRIORITY_CLASS, CREATE_NEW_PROCESS_GROUP, CREATE_NO_WINDOW, NORMAL_PRIORITY_CLASS, SetPriorityClass, WaitForSingleObject,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    ClipCursor, CreateWindowExW, DestroyWindow, GW_CHILD, GetForegroundWindow, GetParent, GetWindow, GetWindowRect, GetWindowThreadProcessId, PostMessageW,
    SWP_ASYNCWINDOWPOS, SWP_NOACTIVATE, SWP_NOZORDER, SetWindowPos, WM_CLOSE, WS_CHILD, WS_CLIPCHILDREN,
    WS_CLIPSIBLINGS, WS_VISIBLE, IsWindowVisible, ShowWindow, SW_HIDE, SW_SHOWNOACTIVATE,
};
use winit::raw_window_handle::{HasWindowHandle, RawWindowHandle};

use super::theme;
use egui_phosphor::regular as icon;
use egui::{RichText, Vec2, Layout, Align, Margin};
use ro_plugins_core::{manifest, resolve};
use tempfile::TempDir;

const START_TIMEOUT: Duration = Duration::from_secs(30);
const STOP_TIMEOUT: Duration = Duration::from_secs(2);

pub(super) struct Preview {
    replay: Option<String>,
    landscape: Vec<String>,
    timeline: String,
    session: Option<Session>,
    /// Read by group() for the next start or switch, which takes it.
    plan: Option<Plan>,
    failure: Option<String>,
    provider: Option<String>,
    focus_setting: Option<String>,
    /// The last edit, when it was made in a slider, a number or a text: a reload waits until that has rested.
    edited: Option<Instant>,
    drafts: Drafts,
    initial: Camera,
    camera: Camera,
    restart: bool,
    pub(super) closing_window: bool,
    comparison: Option<Drafts>,
    resume: bool,
    looping: bool,
    limits: (u32, u32),
}

/// How long an edit rests before the scene loads again for it.
const RELOAD_AFTER: Duration = Duration::from_millis(250);

/// A colour setting as 0xRRGGBB, -1 unless it is exactly six hex digits after an optional '#'.
fn colour_wire(text: &str) -> i32 {
    let hex = text.strip_prefix('#').unwrap_or(text);
    if hex.len() == 6 && hex.bytes().all(|b| b.is_ascii_hexdigit()) { i32::from_str_radix(hex, 16).unwrap_or(-1) } else { -1 }
}

/// The (key, value) Setting messages that apply `value` live, or None when the provider needs a restart.
fn setting_wire(name: &str, setting: &settings::Setting, value: &Value) -> Option<Vec<(String, i32)>> {
    // The renderers read theirs once, when the game starts.
    if name.starts_with("Renderer") { return None; }
    let key = setting.key.as_str();
    let one = |number: i32| Some(vec![(key.to_owned(), number)]);
    match value {
        Value::Int(v) => one(i32::try_from(*v).ok()?),
        Value::Bool(v) => one(i32::from(*v)),
        Value::Float(v) if matches!(name, "RealTimeShadows" | "WeatherEffects" | "EnhancedWater" | "WeaponTrails" | "PostProcessing" | "DamageDigits" | "DayNightCycle") => one((v * 100.0).round() as i32),
        Value::Str(v) if matches!(name, "WeatherEffects" | "PostProcessing" | "DeathGrayscale" | "DamageDigits" | "DayNightCycle") => match &setting.kind {
            settings::Kind::Enum(choices) => one(i32::try_from(choices.iter().position(|choice| &choice.value == v)?).ok()?),
            settings::Kind::String if name == "DamageDigits" => one(colour_wire(v)),
            _ => None,
        },
        Value::List(items) if name == "DamageDigits" => {
            let mut wire = vec![(key.to_owned(), i32::try_from(items.len()).ok()?)];
            for (i, item) in items.iter().enumerate() {
                let Value::Str(text) = item else { return None };
                wire.push((format!("{key}.{i}"), colour_wire(text)));
            }
            Some(wire)
        }
        Value::Float(v) if name == "CamAngle" && key == "Range" => one((v * 2.0).round() as i32),
        Value::Float(v) if name == "Zoom" || name == "CamAngle" => one(v.round() as i32),
        // Spacing moves in steps of 0.00001.
        Value::Float(v) if name == "StableModelDepth" => one((v * 100_000.0).round() as i32),
        _ => None,
    }
}

/// Memory the system can still give out, in bytes: physical, or what the page file limit leaves when that is less.
pub(super) fn free_memory() -> u64 {
    let mut status = MEMORYSTATUSEX { dwLength: size_of::<MEMORYSTATUSEX>() as u32, ..Default::default() };
    // SAFETY: status is a valid MEMORYSTATUSEX with its size set.
    if unsafe { GlobalMemoryStatusEx(&mut status) } == 0 { return 0; }
    status.ullAvailPhys.min(status.ullAvailPageFile)
}

fn setting_scene(plugin: &str, key: &str) -> Option<&'static str> {
    Some(match (plugin, key) {
        ("Critters", "Embers") => "torch",
        ("Critters", "Dragonflies" | "Splashes") => "pool",
        ("Critters", "CaveDrips") => "cave",
        ("Critters", "Underwater") => "underwater",
        ("Critters", _) => "meadow",
        // Straight lines under the water show the bending; the beach's sand does not.
        ("EnhancedWater", "Refraction") => "pool",
        ("EnhancedWater", _) => "lagoon",
        // It smooths shadows on curved slopes, which only the beach has.
        ("RealTimeShadows", "NormalRadius") => "coast",
        ("RealTimeShadows", _) => "village",
        ("ThirdPerson", "Sight") => "far",
        ("BalloonText", key) if key.starts_with("CharInfo") => "login",
        ("BalloonText", _) => "interface",
        ("InputLimits", "GuildNameSpaces") | ("HideFeatures", "CashShop" | "Roulette" | "ShowRoulette") => "interface",
        ("InputLimits", _) | ("HideFeatures", "GravityImages") => "login",
        _ => return None,
    })
}

impl Preview {
    pub(super) fn worker_pid(&self) -> Option<u32> { self.session.as_ref().map(|session| session.child.id()) }

    /// What a worker for this preview would fix at startup (see [`Plan`]), from the client's manifests. The start or
    /// switch that follows uses the same plan.
    pub(super) fn group(&mut self, found: &manifest::Manifests, exe: &Path) -> Option<String> {
        if self.plan.is_none() { self.plan = Plan::of(found, exe.parent()?, self).ok(); }
        self.plan.as_ref().map(|plan| plan.wiring.clone())
    }

    /// Whether this worker can take a preview of `group` in place, once it is ready.
    pub(super) fn takes(&self, group: &str) -> bool { self.session.as_ref().is_some_and(|session| session.takes(group)) }

    pub(super) fn prewarm(&mut self, frame: &eframe::Frame, exe: &Path, size: Vec2) -> io::Result<()> {
        // The native inventory and chat windows have fixed pixel sizes. Fit the complete frame into the panel
        // instead of constructing a clipped UI at the panel's (often very short) height. Login scenes always
        // render at the player's resolution (Session::start).
        let size = if self.camera.hud { size.max(Vec2::new(1024.0, 680.0)) } else { size };
        let bounds = [0, 0, size.x.round() as i32, size.y.round() as i32];
        self.session = Some(Session::start(frame, exe, bounds, self, true)?);
        Ok(())
    }

    /// Lets the worker run after everything else on the machine (`low`), or like any program again.
    pub(super) fn set_low_priority(&self, low: bool) {
        if let Some(session) = &self.session {
            // SAFETY: the session owns the process handle.
            unsafe { SetPriorityClass(session.child.as_raw_handle(), if low { BELOW_NORMAL_PRIORITY_CLASS } else { NORMAL_PRIORITY_CLASS }) };
        }
    }

    pub(super) fn idle(&mut self) -> bool {
        let Some(session) = self.session.as_mut() else { return false };
        if session.embedded && session.control.pending.is_none() {
            return matches!(session.child.try_wait(), Ok(None));
        }
        match session.update(session.bounds, false) {
            Ok(closed) => !closed,
            Err(error) => { eprintln!("Preview preparation: {error}"); false }
        }
    }

    pub(super) fn ready(&self) -> bool { self.session.as_ref().is_some_and(|s| s.embedded) }

    /// Ends the worker without waiting for it. To be dropped once [`Preview::stopped`]: dropping it earlier waits.
    pub(super) fn stop(&mut self) {
        if let Some(session) = &mut self.session { let _ = session.child.kill(); }
    }

    pub(super) fn stopped(&mut self) -> bool { self.session.as_mut().is_none_or(|s| !matches!(s.child.try_wait(), Ok(None))) }

    /// Whether an edit is on its way to the screen in a worker that is running.
    pub(super) fn updating(&self) -> bool { self.session.as_ref().is_some_and(|s| s.switching) || self.ready() && self.needs_reload() }

    /// Whether it still needs a worker, and none failed to start for it.
    pub(super) fn unstarted(&self) -> bool { self.session.is_none() && self.failure.is_none() }

    /// Whether the plugin takes edits in the running game (its PreviewSettingV1).
    pub(super) fn applies_settings(&self) -> bool { self.session.as_ref().is_some_and(|s| s.control.flags & 64 != 0) }

    pub(super) fn hide(&mut self) {
        if let Some(session) = self.session.as_mut().filter(|s| !s.hidden) {
            unsafe { ShowWindow(session.container.0, SW_HIDE) };
            session.hidden = true;
        }
    }

    pub(super) fn renderer_label(&self, ui: &mut egui::Ui) {
        if let Some(session) = self.session.as_ref().filter(|s| s.embedded)
            && let Some(label) = ["", "DX7", "DX9", "DX12", "OpenGL", "Vulkan"].get((session.control.flags >> 8) as usize)
            && !label.is_empty() {
            theme::chip(ui, label, theme::SOFT);
        }
    }

    pub(super) fn scene_picker(&mut self, ui: &mut egui::Ui, plugin: &manifest::Manifest) {
        let current = self.replay.as_deref().and_then(|s| s.strip_suffix(".rrf")).unwrap_or_default();
        let scenes = [("lab", t!("preview.lab")), ("pool", t!("preview.pool")), ("meadow", t!("preview.meadow")),
            ("torch", t!("preview.torch")), ("combat", t!("preview.combat"))];
        let Some((_, caption)) = scenes.iter().find(|(id, _)| *id == current) else { return };
        let mut switch = None;
        egui::ComboBox::from_id_salt("preview_scene").width(ui.available_width().min(190.0)).selected_text(*caption).show_ui(ui, |ui| {
            for (scene, label) in scenes {
                if ui.selectable_label(current == scene, label).clicked() && current != scene { switch = Some(scene); }
            }
        });
        if let Some(scene) = switch {
            match Self::scene(&plugin.name, scene, &self.drafts) {
                Ok(mut next) => {
                    next.comparison = self.comparison.take();
                    *self = next;
                    ui.ctx().request_repaint();
                }
                Err(error) => self.failure = Some(error),
            }
        }
    }

    pub(super) fn inline(&mut self, ui: &mut egui::Ui, frame: &eframe::Frame, exe: &Path, size: Vec2) -> bool {
        if let Some(error) = &self.failure {
            ui.colored_label(theme::RED, error);
            if ui.button(t!("preview.retry")).clicked() { self.failure = None; ui.ctx().request_repaint(); }
            return false;
        }
        if self.session.is_none() {
            if let Err(error) = self.prewarm(frame, exe, size * ui.ctx().pixels_per_point()) {
                self.failure = Some(t!("preview.start_error", error = error));
                ui.ctx().request_repaint();
                return false;
            }
        }
        if !self.ready() {
            if !self.idle() {
                // After a refused switch, the next frame starts a new worker.
                let refused = self.session.take().is_some_and(|session| session.switching);
                if !refused { self.failure = Some(t!("preview.window_timeout").into()); }
            }
            ui.ctx().request_repaint_after(Duration::from_millis(15));
            return false;
        }
        ui.allocate_ui(size, |ui| { self.show(ui, frame, exe, false); });
        if self.closing_window && self.session.is_none() {
            ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
        }
        self.transport(ui);
        true
    }

    /// The scene that shows the edited setting, when it is not the current one.
    fn other_scene(&self) -> Option<&'static str> {
        let scene = setting_scene(self.provider.as_deref()?, self.focus_setting.as_deref()?)?;
        (self.scene_name() != scene).then_some(scene)
    }

    fn scene_name(&self) -> &str { self.replay.as_deref().and_then(|r| r.strip_suffix(".rrf")).unwrap_or("login") }

    /// Whether the last edit shows only once the plugin loads again, or in another scene.
    fn needs_reload(&self) -> bool {
        !self.restart && (self.session.as_ref().is_some_and(|s| s.control.requires_restart) || self.other_scene().is_some())
    }

    /// Whether every edit is on screen: applied live, or loaded again.
    pub(super) fn settled(&self) -> bool {
        self.ready() && !self.restart && !self.needs_reload()
            && self.session.as_ref().is_some_and(|s| s.control.changes.is_empty() && s.control.pending.is_none_or(|(command, _)| command != 8))
    }

    /// The preview to show instead, with the edited settings, once the edits that need the plugin loaded again (or
    /// another scene) have rested. The caller finds it a worker.
    pub(super) fn reload_due(&mut self, ctx: &egui::Context) -> Option<Self> {
        if !self.ready() || !self.needs_reload() { return None; }
        let rest = self.edited.map_or(Duration::ZERO, |edited| RELOAD_AFTER.saturating_sub(edited.elapsed()));
        if !rest.is_zero() {
            ctx.request_repaint_after(rest);
            return None;
        }
        let name = self.provider.clone()?;
        let other = self.other_scene();
        let scene = other.unwrap_or_else(|| self.scene_name()).to_owned();
        let mut next = match Self::scene(&name, &scene, &self.drafts) {
            Ok(next) => next,
            Err(error) => { self.failure = Some(error); return None; }
        };
        next.focus_setting = self.focus_setting.clone();
        if other.is_none() {
            // Same scene: keep the user's view and playback.
            if let Some(session) = &self.session { next.camera = session.control.camera; }
            (next.looping, next.resume) = (self.looping, self.resume);
        }
        ctx.request_repaint();
        Some(next)
    }

    pub(super) fn change(&mut self, name: &str, setting: &settings::Setting, value: &Value) {
        let key = setting.key.as_str();
        if self.provider.as_deref() != Some(name) { return; }
        self.focus_setting = Some(key.to_owned());
        // A switch or a choice is final at the first click.
        self.edited = (!matches!(setting.kind, settings::Kind::Bool | settings::Kind::Enum(_))).then(Instant::now);
        self.drafts.insert((name.to_owned(), key.to_owned()), value.clone());
        let Some(session) = &mut self.session else { return };
        session.control.apply(setting_wire(name, setting, value));
    }

    /// Moves this worker to `next` (another plugin or scene) without a new process when the host can swap the
    /// plugins in place. On success `next` takes over the session; on failure `next` is returned untouched and the
    /// caller starts a new worker for it.
    pub(super) fn retarget(&mut self, exe: &Path, mut next: Preview) -> Result<Preview, Preview> {
        let Some(mut session) = self.session.take() else { return Err(next) };
        if self.restart || self.comparison.is_some() || next.comparison.is_some() || next.provider.is_none() {
            self.session = Some(session);
            return Err(next);
        }
        match session.switch(exe, &mut next) {
            Ok(true) => {
                next.session = Some(session);
                Ok(next)
            }
            Ok(false) => { self.session = Some(session); Err(next) }
            Err(error) => { eprintln!("Preview switch: {error}"); self.session = Some(session); Err(next) }
        }
    }

    pub(super) fn park(&mut self) -> bool {
        let Some(session) = self.session.as_mut() else { return false };
        if !session.embedded || self.restart || self.comparison.is_some() { return false; }
        // SAFETY: this is our own STATIC, not the client HWND. A hidden container suspends the native loop.
        unsafe { ShowWindow(session.container.0, SW_HIDE) };
        session.hidden = true;
        true
    }

    pub(super) fn new(replay: Option<String>, landscape: Vec<String>) -> Self {
        let initial = Camera::from_environment();
        Self { replay, landscape, timeline: String::new(), session: None, plan: None, failure: None, provider: None, focus_setting: None, edited: None, drafts: Drafts::new(), initial, camera: initial,
            restart: false, closing_window: false, comparison: None, resume: false, looping: false, limits: (100, 800) }
    }

    pub(super) fn scene(name: &str, scene: &str, drafts: &Drafts) -> Result<Self, String> {
        if scene == "login" {
            let mut login = Self::new(None, Vec::new());
            login.provider = Some(name.to_owned());
            login.drafts = drafts.clone();
            return Ok(login);
        }
        Ok(Self::from_script(name, Script::builtin(scene)?, drafts))
    }

    pub(super) fn scripted(name: &str, path: &Path) -> Result<Self, String> {
        let text = fs::read_to_string(path).map_err(|e| e.to_string())?;
        Ok(Self::from_script(name, Script::custom(&text)?, &Drafts::new()))
    }

    fn from_script(name: &str, script: Script, drafts: &Drafts) -> Self {
        let initial = script.camera;
        Self { replay: Some(format!("{}.rrf", script.name)), landscape: script.landscape, timeline: script.timeline,
            session: None, plan: None, failure: None, provider: Some(name.to_owned()), focus_setting: None, edited: None, drafts: drafts.clone(), initial, camera: initial,
            restart: false, closing_window: false, comparison: None, resume: script.playback != "paused", looping: script.playback == "loop",
            limits: script.limits }
    }

    pub(super) fn workspace(&mut self, ui: &mut egui::Ui, frame: &eframe::Frame, exe: &Path, plugin: Option<&manifest::Manifest>) -> bool {
        let mut exit = false;
        if let Some(next) = self.reload_due(ui.ctx()) {
            *self = match self.retarget(exe, next) { Ok(next) | Err(next) => next };
        }
        let narrow = ui.available_width() < 790.0;
        egui::Panel::top("preview_header").frame(egui::Frame::new().fill(theme::CHROME).inner_margin(Margin::symmetric(16, 12)))
            .show(ui, |ui| {
                ui.horizontal(|ui| {
                    exit = ui.add(theme::secondary(format!("{}  {}", icon::ARROW_LEFT, t!("preview.close"))).min_size(Vec2::new(0.0, 34.0))).on_hover_text("Esc").clicked();
                    ui.separator();
                    ui.heading(plugin.map_or_else(|| self.replay.as_deref().unwrap_or(t!("preview.login")), |m| m.name.as_str()));
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if let Some(session) = &self.session {
                            let (label, color) = if session.stopping.is_some() { (t!("preview.stopping"), theme::MUTED) }
                                else if session.embedded { (t!("preview.ready"), theme::GREEN) } else { (t!("preview.starting"), theme::AMBER) };
                            theme::chip(ui, label, color);
                            if let Some(renderer) = ["", "DX7", "DX9", "DX12", "OpenGL", "Vulkan"].get((session.control.flags >> 8) as usize) {
                                ui.weak(*renderer).on_hover_text(format!("PID {}", session.child.id()));
                            }
                        }
                    });
                });
            });
        if let Some(plugin) = plugin {
            let width = (ui.available_width() * 0.32).clamp(304.0, 384.0);
            let panel = if narrow { egui::Panel::bottom("preview_inspector").exact_size(ui.available_height() * 0.36) }
                else { egui::Panel::right("preview_inspector").exact_size(width) };
            panel.resizable(false).frame(egui::Frame::new().fill(theme::SURFACE).inner_margin(16)).show(ui, |ui| {
                egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| self.inspector(ui, plugin));
            });
        }
        egui::Panel::bottom("preview_transport").frame(egui::Frame::new().fill(theme::CHROME).inner_margin(Margin::symmetric(14, 10)))
            .show(ui, |ui| self.transport(ui));
        egui::CentralPanel::default().frame(egui::Frame::new().fill(theme::BG).inner_margin(12)).show(ui, |ui| {
            self.show(ui, frame, exe, exit || (!ui.ctx().egui_wants_keyboard_input() && ui.input(|i| i.key_pressed(egui::Key::Escape))))
        }).inner
    }

    fn inspector(&mut self, ui: &mut egui::Ui, plugin: &manifest::Manifest) {
        ui.spacing_mut().interact_size.y = 34.0;
        theme::section(ui, t!("preview.scene"));
        self.scene_picker(ui, plugin);
        ui.add_space(6.0);
        ui.label(RichText::new(t!("preview.temporary")).size(13.0).color(theme::SOFT));
        let Some(session) = &mut self.session else { return };
        let controls = &mut session.control;
        if !plugin.settings.is_empty() {
            ui.add_space(6.0);
            ui.separator();
            ui.horizontal(|ui| {
                ui.strong(t!("preview.adjust"));
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    if ui.add_enabled(!self.drafts.is_empty() && self.comparison.is_none(), egui::Button::new(icon::ARROW_COUNTER_CLOCKWISE)).on_hover_text(t!("preview.discard")).clicked() {
                        self.drafts.clear();
                        self.focus_setting = None;
                        self.restart = true;
                    }
                });
            });
            let label = if self.comparison.is_some() { t!("preview.restore") } else { t!("preview.defaults") };
            if ui.add_enabled(session.embedded && !self.restart, theme::secondary(label).fill(theme::SURFACE_HOVER).min_size(Vec2::new(ui.available_width(), 34.0))).clicked() {
                if let Some(edits) = self.comparison.take() {
                    self.drafts = edits;
                } else {
                    self.comparison = Some(self.drafts.clone());
                    for setting in &plugin.settings {
                        self.drafts.insert((plugin.name.clone(), setting.key.clone()), setting.default.clone());
                    }
                }
                self.restart = true;
            }
            for setting in settings::display_order(&plugin.settings) {
                if !setting.is_shown(|key| self.drafts.get(&(plugin.name.clone(), key.to_owned())).or_else(|| plugin.setting(key).map(|s| s.current()))) { continue; }
                let id = (plugin.name.clone(), setting.key.clone());
                let mut value = self.drafts.get(&id).unwrap_or_else(|| setting.current()).clone();
                let previous = value.clone();
                ui.add_space(4.0);
                ui.push_id(&setting.key, |ui| {
                    ui.add_enabled_ui(session.embedded && self.comparison.is_none(), |ui| {
                        let label = super::setting_text(&plugin.name, &setting.key, "label", &setting.label);
                        let help = super::setting_text(&plugin.name, &setting.key, "description", &setting.description);
                        ui.label(RichText::new(label).color(theme::TEXT)).on_hover_text(help);
                        ui.spacing_mut().slider_width = (ui.available_width() - 76.0).max(64.0);
                        match (&setting.kind, &mut value) {
                            (settings::Kind::Bool, Value::Bool(v)) => {
                                let (rect, _) = ui.allocate_exact_size(Vec2::new(42.0, 24.0), egui::Sense::hover());
                                theme::toggle(ui, rect, ui.id().with("switch"), v, ui.is_enabled());
                            }
                            (settings::Kind::Int { min:Some(a), max:Some(b) }, Value::Int(v)) => { ui.add(egui::Slider::new(v, *a..=*b)); }
                            (settings::Kind::Float { min:Some(a), max:Some(b), step }, Value::Float(v)) => {
                                // egui rounds to the step on every frame, untouched too, and can pass the maximum by a
                                // rounding error. Only a move is an edit.
                                let (step, mut next) = (step.unwrap_or(0.01), *v);
                                ui.add(egui::Slider::new(&mut next, *a..=*b).step_by(step));
                                if (next - *v).abs() > step / 2.0 { *v = next.clamp(*a, *b); }
                            }
                            (settings::Kind::Enum(choices), Value::Str(v)) => {
                                let caption = |choice: &settings::Choice| {
                                    let key = format!("{}.{}.{}.label", plugin.name, setting.key, crate::i18n::choice_key(&choice.value));
                                    crate::i18n::plugin_text(&key, &choice.label).to_owned()
                                };
                                let selected = choices.iter().find(|c| c.value == *v).map(caption).unwrap_or_else(|| v.clone());
                                egui::ComboBox::from_id_salt("value").width(ui.available_width()).selected_text(selected).show_ui(ui, |ui| {
                                    for choice in choices { ui.selectable_value(v, choice.value.clone(), caption(choice)); }
                                });
                            }
                            _ => { super::setting_field(ui, &plugin.name, setting, &mut value, true, None); }
                        }
                    });
                });
                if value == previous { continue; }
                self.focus_setting = Some(setting.key.clone());
                self.edited = (!matches!(setting.kind, settings::Kind::Bool | settings::Kind::Enum(_))).then(Instant::now);
                controls.apply(setting_wire(&plugin.name, setting, &value));
                self.drafts.insert(id, value);
            }
        }
        if controls.flags & 9 == 9 && !self.provider.as_deref().is_some_and(owns_camera) {
            ui.separator();
            egui::CollapsingHeader::new(t!("preview.camera")).show(ui, |ui| {
                let view = &mut controls.camera;
                ui.spacing_mut().slider_width = (ui.available_width() - 90.0).max(64.0);
                ui.label(t!("preview.rotation"));
                ui.add(egui::Slider::new(&mut view.yaw, 0..=359).suffix("°"));
                ui.label(t!("preview.distance"));
                ui.add(egui::Slider::new(&mut view.distance, self.limits.0..=self.limits.1));
                ui.label(t!("preview.tilt"));
                ui.add(egui::Slider::new(&mut view.tilt, 10..=89).suffix("°"));
            });
        }
    }

    fn transport(&mut self, ui: &mut egui::Ui) {
        ui.spacing_mut().interact_size.y = 34.0;
        ui.horizontal_wrapped(|ui| {
            if let Some(session) = &mut self.session {
                if session.control.flags & 3 == 3 {
                    let playing = session.control.flags & 4 != 0;
                    let action = if playing { t!("preview.pause") } else { t!("preview.play") };
                    if ui.add(theme::primary(action).min_size(Vec2::new(80.0, 34.0))).clicked() {
                        session.control.queued = if playing { 4 } else { 3 };
                        self.resume = !playing;
                    }
                    if ui.button(t!("preview.restart")).clicked() {
                        session.control.queued = 5;
                        self.resume = playing;
                    }
                    if ui.checkbox(&mut self.looping, t!("preview.loop")).changed() && !self.timeline.is_empty() {
                        self.resume = playing;
                        self.restart = true;
                    }
                    if session.control.flags & 32 != 0 {
                        if (self.looping || session.control.queued == 3) && session.control.pending.is_none() {
                            session.control.queued = 5;
                            self.resume = true;
                        } else if !self.looping { self.resume = false; }
                    } else if self.resume && !playing && session.control.queued == 0 && session.control.pending.is_none() {
                        session.control.queued = 3;
                    }
                }
            }
            if let Some(session) = self.session.as_mut().filter(|s| s.control.flags & 9 == 9) {
                ui.separator();
                ui.checkbox(&mut session.control.camera.hud, "HUD");
                if ui.button(t!("preview.reset")).clicked() {
                    session.control.camera = self.initial;
                    session.control.reset_view = true;
                }
                let hint = match self.provider.as_deref() {
                    Some("ThirdPerson") => t!("preview.look_controls"),
                    Some(name) if owns_camera(name) => t!("preview.game_controls"),
                    _ => t!("preview.gestures"),
                };
                let size = ui.painter().layout_no_wrap(hint.into(), egui::TextStyle::Body.resolve(ui.style()), theme::MUTED).size();
                if ui.available_size_before_wrap().x > size.x + 24.0 { ui.weak(hint); }
            } else if self.failure.is_none() && !self.session.as_ref().is_some_and(|s| s.embedded) {
                ui.spinner();
                ui.weak(t!("preview.starting"));
            }
        });
    }

    fn show(&mut self, ui: &mut egui::Ui, frame: &eframe::Frame, exe: &Path, exit: bool) -> bool {
        self.closing_window |= ui.ctx().input(|input| input.viewport().close_requested());
        let close = exit || self.closing_window;
        if close && !self.closing_window && self.provider.is_some() && self.park() { return true; }
        if let Some(message) = &self.failure {
            let retry = ui.vertical_centered(|ui| {
                ui.add_space(ui.available_height() * 0.32);
                ui.colored_label(theme::RED, message);
                ui.add(theme::primary(t!("preview.retry"))).clicked()
            }).inner;
            if retry {
                self.failure = None;
                ui.ctx().request_repaint();
            }
            return close;
        }
        let (rect, _) = ui.allocate_exact_size(ui.available_size(), egui::Sense::hover());
        let mut rect = rect.intersect(ui.clip_rect());
        // A child swap chain retains its initial aspect ratio. Fit it instead of stretching characters when
        // the inspector moves below the scene or a localized transport bar changes height.
        if let Some(session) = &self.session {
            let size = session.surface;
            let fit = (rect.size() / size).min_elem();
            if fit > 0.0 { rect = egui::Rect::from_center_size(rect.center(), size * fit); }
        }
        let scale = ui.ctx().pixels_per_point();
        let x = (rect.left() * scale).round() as i32;
        let y = (rect.top() * scale).round() as i32;
        let bounds = [x, y, (rect.right() * scale).round() as i32 - x, (rect.bottom() * scale).round() as i32 - y];
        if self.session.is_none() {
            if close || bounds[2] <= 0 || bounds[3] <= 0 {
                return close;
            }
            match Session::start(frame, exe, bounds, self, false) {
                Ok(session) => self.session = Some(session),
                Err(error) => {
                    self.failure = Some(t!("preview.start_error", error = error));
                    ui.ctx().request_repaint();
                    return false;
                }
            }
        }
        let session = self.session.as_mut().unwrap();
        // The game's window is above everything egui paints: leave holes where menus, lists and tooltips are.
        if session.gestures.focused() && egui::Popup::is_any_open(ui.ctx()) { egui::Popup::close_all(ui.ctx()); }
        let holes = overlays(ui.ctx(), scale, bounds);
        // An overlay's rectangle is known only after the frame that shows or closes it.
        if !holes.is_empty() { ui.ctx().request_repaint_after(Duration::from_millis(50)); }
        session.clip(holes, bounds);
        if session.hidden {
            session.hidden = false;
            session.next_poll = Instant::now();
            // SAFETY: position the manager-owned container before revealing it, without taking focus.
            unsafe {
                SetWindowPos(session.container.0, null_mut(), x, y, bounds[2], bounds[3], SWP_NOACTIVATE | SWP_NOZORDER);
                ShowWindow(session.container.0, SW_SHOWNOACTIVATE);
            }
        }
        if !self.restart || self.replay == session.replay { self.camera = session.control.camera; }
        match session.update(bounds, close || self.restart) {
            Ok(true) => {
                self.session = None;
                if std::mem::take(&mut self.restart) && !close {
                    if self.replay.as_deref() != Some("custom.rrf")
                        && let (Some(name), Some(key)) = (&self.provider, &self.focus_setting)
                        && let Some(scene) = setting_scene(name, key)
                        && self.replay.as_deref().and_then(|r| r.strip_suffix(".rrf")).unwrap_or("login") != scene {
                        match Self::scene(name, scene, &self.drafts) {
                            Ok(mut next) => {
                                next.focus_setting = self.focus_setting.take();
                                next.comparison = self.comparison.take();
                                *self = next;
                            }
                            Err(error) => self.failure = Some(error),
                        }
                    }
                    ui.ctx().request_repaint();
                    return false;
                }
                true
            }
            Ok(false) => {
                if close {
                    // Keep pumping messages while the game handles WM_CLOSE, including for the title-bar X.
                    ui.ctx().send_viewport_cmd(egui::ViewportCommand::CancelClose);
                }
                ui.ctx().request_repaint_after(session.next_poll.saturating_duration_since(Instant::now()));
                false
            }
            Err(error) => {
                // As in inline().
                if self.session.take().is_some_and(|session| session.switching) { eprintln!("Preview switch: {error}"); }
                else { self.failure = Some(error.to_string()); }
                ui.ctx().request_repaint();
                close
            }
        }
    }
}

/// Plugins whose subject is the camera: their preview keeps the game's own camera and mouse controls.
fn owns_camera(name: &str) -> bool {
    matches!(name, "CamAngle" | "FixWheelZoom" | "FreeIndoorCamera" | "ThirdPerson" | "Zoom")
}

/// What egui shows above its panels over `bounds`, in the container's pixels: [left, top, right, bottom].
fn overlays(ctx: &egui::Context, scale: f32, [x, y, width, height]: [i32; 4]) -> Vec<[i32; 4]> {
    let mut holes: Vec<[i32; 4]> = ctx.memory(|memory| {
        memory.areas().visible_layer_ids().into_iter().filter(|layer| layer.order > egui::Order::Background)
            .filter_map(|layer| memory.area_rect(layer.id))
            .map(|r| [(r.left() * scale).floor() as i32 - x, (r.top() * scale).floor() as i32 - y,
                (r.right() * scale).ceil() as i32 - x, (r.bottom() * scale).ceil() as i32 - y])
            .map(|[l, t, r, b]| [l.max(0), t.max(0), r.min(width), b.min(height)])
            .filter(|[l, t, r, b]| l < r && t < b).collect()
    });
    holes.sort_unstable();
    holes
}

/// The manager's UI thread owns this HWND, including on launch failure.
struct Container(HWND);

impl Container {
    fn new(frame: &eframe::Frame, [x, y, width, height]: [i32; 4], hidden: bool) -> io::Result<Self> {
        let RawWindowHandle::Win32(handle) = frame.window_handle().map_err(io::Error::other)?.as_raw() else {
            return Err(io::Error::other(t!("preview.unsupported")));
        };
        // SAFETY: the parent is this frame's window, STATIC is a system class and takes no creation data.
        let hwnd = unsafe {
            CreateWindowExW(
                0, windows_sys::w!("STATIC"), null(), WS_CHILD | (if hidden { 0 } else { WS_VISIBLE }) | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | SS_BLACKRECT,
                x, y, width, height, handle.hwnd.get() as HWND, null_mut(), null_mut(), null(),
            )
        };
        if hwnd.is_null() { Err(io::Error::last_os_error()) } else { Ok(Self(hwnd)) }
    }

    fn game(&self, pid: u32) -> Option<HWND> {
        let mut owner = 0;
        // SAFETY: query only our container's direct child; the output lives through the call.
        unsafe {
            let game = GetWindow(self.0, GW_CHILD);
            if game.is_null() || GetWindowThreadProcessId(game, &mut owner) == 0 || owner != pid {
                return None;
            }
            Some(game)
        }
    }
}

impl Drop for Container {
    fn drop(&mut self) {
        // SAFETY: this is the child we created on this UI thread, never the game's HWND.
        unsafe { DestroyWindow(self.0) };
    }
}

/// The only job handle stays in the manager. Windows closes it even if the manager crashes.
fn preview_job() -> io::Result<OwnedHandle> {
    // SAFETY: an unnamed, non-inheritable job with default security; take ownership exactly once.
    let job = unsafe {
        let handle = CreateJobObjectW(null(), null());
        if handle.is_null() {
            return Err(io::Error::last_os_error());
        }
        OwnedHandle::from_raw_handle(handle)
    };
    let mut limits = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    // SAFETY: limits matches the information class and remains valid for the call.
    let ok = unsafe {
        SetInformationJobObject(job.as_raw_handle(), JobObjectExtendedLimitInformation, std::ptr::from_ref(&limits).cast(),
            size_of_val(&limits) as u32)
    };
    if ok == 0 { Err(io::Error::last_os_error()) } else { Ok(job) }
}

struct Snapshot {
    // Release the lease before TempDir removes the tree.
    _lease: fs::File,
    directory: TempDir,
}

impl Snapshot {
    fn new(root: &Path) -> io::Result<Self> {
        const MARKER: &str = ".ro-plugin-manager-snapshot-v1";
        let directory = tempfile::Builder::new().prefix("ro-preview-").tempdir_in(root)?;
        let lease = fs::File::create_new(directory.path().join(MARKER))?;
        lease.try_lock()?;
        // A killed manager never runs TempDir::drop. Only reclaim our marked, unleased directories;
        // never follow a junction, touch other temp files or race a concurrent manager's creation.
        for entry in fs::read_dir(root)?.flatten() {
            let path = entry.path();
            if path == directory.path() || !entry.file_name().to_string_lossy().starts_with("ro-preview-") { continue; }
            use std::os::windows::fs::MetadataExt;
            let Ok(meta) = path.symlink_metadata() else { continue };
            if !meta.is_dir() || meta.file_attributes() & 0x400 != 0 { continue; }
            let Ok(marker) = fs::OpenOptions::new().read(true).write(true).open(path.join(MARKER)) else { continue };
            if marker.try_lock().is_ok() && marker.metadata().is_ok_and(|m| m.len() == 1) {
                let _ = fs::remove_dir_all(&path);
            }
        }
        lease.set_len(1)?;
        Ok(Self { _lease: lease, directory })
    }

    fn path(&self) -> &Path { self.directory.path() }
}

/// The kind of scene a worker is started for: "login" (no replay), "hud" (a surface large enough for the game's
/// windows, with the item tables), "items" (the item tables) or "room" (neither: the fastest start).
fn kind(preview: &Preview, category: &str) -> &'static str {
    if preview.replay.is_none() { return "login"; }
    if preview.initial.hud { return "hud"; }
    let items = matches!(category, "Character" | "Performance") || matches!(preview.provider.as_deref(), Some("MapDebug" | "DebugTools" | "MagicPowerGlow" | "WeaponTrails"));
    if items { "items" } else { "room" }
}

/// The plugins a preview runs, read once for a start or a switch.
struct Plan {
    selected: manifest::Manifests,
    night: bool,
    /// What a worker fixes at startup for its whole life, so what a switch in place must keep: the kind of scene, a
    /// renderer the previewed plugin asks for, and the `unload = "restart"` plugins with their settings (the host never
    /// reloads them).
    wiring: String,
}

impl Plan {
    fn read(dir: &Path, preview: &Preview) -> io::Result<Self> {
        Self::of(&manifest::manifests(&dir.join("plugins")).0, dir, preview)
    }

    /// From manifests already read.
    fn of(found: &manifest::Manifests, dir: &Path, preview: &Preview) -> io::Result<Self> {
        use std::hash::{DefaultHasher, Hash, Hasher};
        let (selected, night) = selected_manifests(found, dir, preview)?;
        let name = preview.provider.as_deref().unwrap_or_default();
        let category = selected.get(name).map_or("", |m| m.category.as_str());
        let mut fixed = DefaultHasher::new();
        for plugin in selected.values().filter(|m| !m.live) {
            (&plugin.name, plugin.version.to_string()).hash(&mut fixed);
            for setting in &plugin.settings {
                // With the edits: the host refuses to reload such a plugin, so an edited one needs a worker of its own.
                let value = preview.drafts.get(&(plugin.name.clone(), setting.key.clone())).unwrap_or_else(|| setting.current());
                (&setting.key, format!("{value:?}")).hash(&mut fixed);
            }
        }
        let wiring = format!("{}|{}|{:x}", kind(preview, category), backend(name).unwrap_or_default(), fixed.finish());
        Ok(Self { selected, night, wiring })
    }
}

/// The renderer a plugin's preview must run on; None: the player's.
fn backend(name: &str) -> Option<&'static str> {
    match name {
        "RendererDX12" | "RendererCore" | "Upscaler" | "DX12Diagnostics" | "ScreenshotQuality" => Some("RendererDX12"),
        "RendererOpenGL" => Some("RendererOpenGL"),
        "RendererVulkan" => Some("RendererVulkan"),
        _ => None,
    }
}

/// The windowed resolution the game starts at: WIDTH and HEIGHT from SaveData/OptionInfo.lua, with
/// ServiceOptions' rule (missing, or a height below 664, gives 1024 x 768).
fn login_resolution(dir: &Path) -> (i32, i32) {
    let text = fs::read_to_string(dir.join("SaveData").join("OptionInfo.lua")).unwrap_or_default();
    let option = |key: &str| text.lines().find_map(|line| {
        let value = line.trim().strip_prefix(&format!("OptionInfoList[\"{key}\"]"))?.trim().strip_prefix('=')?;
        value.trim().parse::<i32>().ok()
    });
    match (option("WIDTH"), option("HEIGHT")) {
        (Some(width), Some(height)) if width > 0 && height >= 664 => (width, height),
        _ => (1024, 768),
    }
}

/// Directory holding every preview's private state; abandoned ones are reclaimed when the next is created.
fn scratch_root() -> io::Result<std::path::PathBuf> {
    let scratch = std::env::temp_dir().join("ro-plugins-preview-state");
    fs::create_dir_all(&scratch)?;
    Ok(scratch)
}

/// The RO_PREVIEW_* / RO_BENCH_* variables a preview runs with (None removes one). The same list starts a worker and
/// is written to switch.txt for a worker that switches in place, so both paths see identical settings.
fn environment(dir: &Path, preview: &Preview, state: &Path) -> io::Result<Vec<(&'static str, Option<std::ffi::OsString>)>> {
    use std::ffi::OsString;
    let mut env: Vec<(&'static str, Option<OsString>)> = Vec::new();
    let mut set = |key: &'static str, value: Option<OsString>| env.push((key, value));
    set("RO_PREVIEW_STEPS", Some(preview.timeline.clone().into()));
    set("RO_PREVIEW_REPEAT", (preview.looping && !preview.timeline.is_empty()).then(|| "1".into()));
    set("RO_PREVIEW_CLIP_MS", None);
    let provider = preview.provider.as_deref();
    set("RO_PREVIEW_FREE_CAMERA", provider.filter(|n| owns_camera(n)).map(|_| "1".into()));
    set("RO_BENCH_PAN", provider.filter(|n| matches!(*n, "RendererCore" | "RendererDX12" | "RendererOpenGL" | "RendererVulkan")).map(|_| "8".into()));
    let (mut command, mut grf, mut category) = (None, None, None);
    if let Some(name) = provider {
        let replays = state.join("Replay");
        if !replays.is_dir() { fs::create_dir(&replays)?; }
        let manifest = manifest::Manifest::read(&state.join("plugins").join(format!("{name}.toml"))).map_err(io::Error::other)?;
        if name == "GrfSlashCommand" && let Some(Value::Str(text)) = manifest.setting("Command").map(|s| s.current()) {
            command = Some(OsString::from(text));
            if let Some(Value::Str(file)) = manifest.setting("Grf").map(|s| s.current()) { grf = Some(dir.join(file).into_os_string()); }
        }
        category = Some(OsString::from(manifest.category));
    }
    set("RO_PREVIEW_PRIVATE_REPLAY", provider.map(|_| state.as_os_str().to_owned()));
    set("RO_PREVIEW_PROVIDER", provider.map(OsString::from));
    set("RO_PREVIEW_CHAT_COMMAND", command);
    set("RO_PREVIEW_CHAT_GRF", grf);
    set("RO_PREVIEW_SETTING", provider.and(preview.focus_setting.as_deref()).map(OsString::from));
    // Fixed for the worker's life: kind() is part of its wiring.
    let items = matches!(kind(preview, category.as_deref().and_then(|c| c.to_str()).unwrap_or_default()), "hud" | "items");
    set("RO_PREVIEW_ITEMS", items.then(|| "1".into()));
    set("RO_PREVIEW_CATEGORY", category);
    let [map, x, y] = match preview.landscape.as_slice() { [m, x, y] => [Some(m), Some(x), Some(y)], _ => [None, None, None] };
    set("RO_PREVIEW_MAP", map.map(OsString::from));
    set("RO_PREVIEW_X", x.map(OsString::from));
    set("RO_PREVIEW_Y", y.map(OsString::from));
    set("RO_PREVIEW_REPLAY", preview.replay.as_deref().map(OsString::from));
    Ok(env)
}

/// Keep only the selected manifests and their dependencies. The host still loads DLLs from the matched client.
/// The plugins a preview runs (the provider, its companions, renderers, BenchmarkScene, PreviewScene and all their
/// dependencies), by manifest, with the folder's manifests.
fn selected_manifests(found: &manifest::Manifests, dir: &Path, preview: &Preview) -> io::Result<(manifest::Manifests, bool)> {
    let plugins = dir.join("plugins");
    let requested = preview.provider.clone().unwrap_or_else(|| std::env::var("RO_PLUGINS_ONLY").unwrap_or_default());
    let mut selected = BTreeSet::new();
    // Lights and glowing specks barely show by day. Whole plugins, not single settings: a live edit loads no companion.
    let night = matches!(requested.as_str(), "LitWindows" | "TorchFire" | "AmbientParticles")
        || (requested == "Critters" && matches!(preview.focus_setting.as_deref(), Some("NightFireflies" | "Embers")));
    if preview.provider.is_some() {
        let disabled = manifest::read_disabled(&plugins);
        let backend = backend(&requested);
        let companions: &[&str] = match requested.as_str() {
            "MinResolution" => &["LiveResolution"],
            // The game's own frame has no system menu, so Windows draws no title bar icon without WindowFrame.
            "WindowIcon" => &["WindowFrame"],
            // A page for the control panel to show.
            "GameControl" => &["DayNightCycle"],
            "Foliage" => &["Grass"],
            // It works on SmoothTerrain's ground, in the low sun DayNightCycle can set.
            "RealTimeShadows" if preview.focus_setting.as_deref() == Some("NormalRadius") => &["SmoothTerrain", "DayNightCycle"],
            // The light direction shows in the shadows.
            "DayNightCycle" => &["LitWindows", "TorchFire", "RealTimeShadows"],
            _ if night => &["DayNightCycle"],
            _ => &[],
        };
        for &name in companions {
            if !found.contains_key(name) { return Err(io::Error::other(t!("preview.missing_plugin", name = name))); }
            selected.extend(resolve::requirements(found, name));
        }
        for driver in ["RendererDX12", "RendererOpenGL", "RendererVulkan"] {
            if found.contains_key(driver) && (!manifest::is_disabled(&disabled, driver) || backend == Some(driver)) {
                selected.extend(resolve::requirements(found, driver));
            }
        }
    }
    // The game's own texts (msgstringtable, window titles, Lua tables) come from the client's data. The manager's
    // translation (ROenglishRE, English) is loose files the game reads only through these plugins. No manager language
    // is Korean, so the preview uses it whenever it is installed (Spanish and Portuguese fall back to English, the
    // only game translation there is); without it the client's own Korean data stays.
    if plugins.join(ro_plugins_core::translation::MANIFEST_FILE).is_file() {
        for name in ro_plugins_core::translation::PLUGINS.iter().filter(|name| found.contains_key(**name)) {
            selected.extend(resolve::requirements(found, name));
        }
    }
    // Restart-only libraries that live previewed plugins depend on (GraphicsCore, RenderLayer, ...) are loaded by every
    // worker from the start, so selecting one of those plugins swaps only live plugins in place instead of needing a
    // new worker for a library that cannot join a running game.
    if preview.provider.is_some() {
        for plugin in found.values().filter(|m| m.live && m.previews.iter().any(|p| matches!(p, manifest::Preview::Live { .. }))) {
            selected.extend(resolve::requirements(found, &plugin.name).into_iter()
                .filter(|name| *name != plugin.name && found.get(name).is_some_and(|m| !m.live)));
        }
    }
    if preview.replay.is_some() && found.contains_key("BenchmarkScene") {
        selected.extend(resolve::requirements(found, "BenchmarkScene"));
    }
    for name in requested.split([',', ';', ' ']).filter(|s| !s.is_empty()).chain(["PreviewScene"]) {
        let plugin = found.values().find(|m| m.name.eq_ignore_ascii_case(name))
            .ok_or_else(|| io::Error::other(t!("preview.missing_plugin", name = name)))?;
        selected.extend(resolve::requirements(found, &plugin.name));
    }
    let selected: manifest::Manifests = found.iter().filter(|(name, _)| selected.contains(*name)).map(|(name, m)| (name.clone(), m.clone())).collect();
    Ok((selected, night))
}

fn snapshot(dir: &Path, preview: &Preview, plan: Plan, state: &Path) -> io::Result<String> {
    let plugins = dir.join("plugins");
    let Plan { selected, night, .. } = plan;
    let predicted = resolve::predict_from(&selected, &manifest::stems(&plugins, "dll"), &[]);
    let only = selected.keys().map(String::as_str).collect::<Vec<_>>().join(",");
    if only.len() >= 8192 || !only.is_ascii() {
        return Err(io::Error::other(t!("preview.selection")));
    }
    let destination = state.join("plugins");
    // A switch updates the snapshot: only the manifests of this selection remain, and most of them are the same.
    fs::create_dir_all(&destination)?;
    let files: BTreeSet<_> = selected.values().filter_map(|plugin| plugin.path.file_name()).collect();
    for entry in fs::read_dir(&destination)? {
        let entry = entry?;
        if !files.contains(entry.file_name().as_os_str()) { fs::remove_file(entry.path())?; }
    }
    for (name, plugin) in selected {
        let prediction = &predicted[&name];
        if prediction.state != resolve::State::Loaded {
            return Err(io::Error::other(format!("{name}: {}", prediction.reason)));
        }
        let target = destination.join(plugin.path.file_name().unwrap());
        let text = fs::read(&plugin.path)?;
        if fs::read(&target).ok().as_ref() != Some(&text) { fs::write(&target, text)?; }
        if night && name == "DayNightCycle" {
            for (key, value) in [("TimeOfDay", toml_edit::value("Fixed")), ("FixedTime", toml_edit::value(1320))] {
                manifest::Manifest::read(&target).map_err(io::Error::other)?.write_value(key, Some(&value)).map_err(io::Error::other)?;
            }
        }
        if preview.provider.is_none() && std::env::var("RO_PREVIEW_VARIANT_PLUGIN").as_deref() == Ok(name.as_str()) {
            let key = std::env::var("RO_PREVIEW_VARIANT_KEY").map_err(io::Error::other)?;
            let value = std::env::var("RO_PREVIEW_VARIANT_VALUE").map_err(io::Error::other)?;
            let manifest = manifest::Manifest::read(&target).map_err(io::Error::other)?;
            if !matches!(manifest.setting(&key).map(|s| &s.kind), Some(settings::Kind::Enum(_))) {
                return Err(io::Error::other("Expected an enum for preview variant capture"));
            }
            manifest.write_value(&key, Some(&toml_edit::value(value))).map_err(io::Error::other)?;
        }
        // Never write the installed game's logs from a demo. GameControl starts no server in a preview, whatever Enabled says.
        let disabled: &[&str] = match name.as_str() {
            "DebugTools" => &["CrashCommand", "PingLog", "ResourceLog"],
            _ => &[],
        };
        for key in disabled {
            manifest::Manifest::read(&target).map_err(io::Error::other)?.write_value(key, Some(&toml_edit::value(false))).map_err(io::Error::other)?;
        }
        for ((owner, key), value) in &preview.drafts {
            if owner == &name && !disabled.contains(&key.as_str()) {
                let manifest = manifest::Manifest::read(&target).map_err(io::Error::other)?;
                // The host reloads a plugin whose settings text changed: an edit back to the same value changes nothing.
                if manifest.setting(key).is_some_and(|setting| setting.current() == value) { continue; }
                manifest.write_value(key, Some(&toml_edit::Item::Value(value.to_toml()))).map_err(io::Error::other)?;
            }
        }
        // For the same reason, a value equal to the default is left out, as before the setting was ever edited.
        if preview.provider.as_deref() == Some(name.as_str()) {
            let manifest = manifest::Manifest::read(&target).map_err(io::Error::other)?;
            for setting in manifest.settings.iter().filter(|s| s.is_set() && s.current() == &s.default) {
                manifest.write_value(&setting.key, None).map_err(io::Error::other)?;
            }
        }
    }
    Ok(only)
}

#[derive(Clone, Copy, PartialEq)]
struct Camera {
    yaw: u32,
    distance: u32,
    tilt: u32,
    hud: bool,
}

impl Default for Camera {
    fn default() -> Self { Self { yaw: 0, distance: 350, tilt: 45, hud: false } }
}

impl Camera {
    fn from_environment() -> Self {
        let read = |key| std::env::var(key).ok()?.parse::<i32>().ok();
        Self { yaw: read("RO_BENCH_ROTATION").unwrap_or(0).rem_euclid(360) as u32,
            distance: read("RO_BENCH_ZOOM").unwrap_or(350).clamp(100, 800) as u32,
            tilt: read("RO_BENCH_PITCH").unwrap_or(-45).clamp(-89,-10).unsigned_abs(),
            hud: read("RO_BENCH_HIDE_HUD") == Some(0) }
    }
}

// One outstanding 64-byte request and a 24-byte reply on inherited pipes. Never send pointers across
// the manager/client bitness boundary. The peer validates commands in PreviewScene::PumpPreview.
#[derive(Default)]
struct Control {
    seq: u32,
    pending: Option<(u32, Instant)>,
    flags: u32,
    queued: u32,
    camera: Camera,
    sent_camera: Option<Camera>,
    /// Reset view: the camera applies even where it equals the last one sent, since the user can have dragged it.
    reset_view: bool,
    changes: BTreeMap<String, i32>,
    requires_restart: bool,
    /// The worker rejected a Switch: the caller replaces it with a new worker.
    switch_failed: bool,
}

impl Control {
    const VERSION: u32 = 0x52500002;

    fn send(&mut self, child: &mut Child, command: u32) -> io::Result<()> {
        self.seq = self.seq.wrapping_add(1);
        let mut bytes = [0; 64];
        let mut words = [Self::VERSION, self.seq, command, 0, 0, 0];
        if command == 8 {
            let (key, value) = self.changes.pop_first().unwrap();
            bytes[24..24 + key.len()].copy_from_slice(key.as_bytes());
            words[3] = value as u32;
        }
        if command == 7 {
            let view = self.camera;
            let reset = std::mem::take(&mut self.reset_view) as u32;
            words[3..].copy_from_slice(&[view.yaw, view.distance, view.tilt | (reset << 30) | ((view.hud as u32) << 31)]);
            self.sent_camera = Some(view);
        }
        for (out, word) in bytes.chunks_exact_mut(4).zip(words) {
            out.copy_from_slice(&word.to_le_bytes());
        }
        child.stdin.as_mut().unwrap().write_all(&bytes)?;
        self.pending = Some((command, Instant::now()));
        Ok(())
    }

    /// Queues a setting's live messages; anything the worker cannot take (no settings export, a key of 40 bytes or
    /// more, no live encoding) asks for a restart instead.
    fn apply(&mut self, wire: Option<Vec<(String, i32)>>) {
        match wire.filter(|entries| self.flags & 16 != 0 && entries.iter().all(|(key, _)| key.len() < 40)) {
            Some(entries) => self.changes.extend(entries),
            None => self.requires_restart = true,
        }
    }

    fn camera_changed(&self) -> bool {
        self.flags & 9 == 9 && (self.reset_view || self.sent_camera != Some(self.camera))
    }

    fn poll(&mut self, child: &mut Child) -> io::Result<()> {
        if self.pending.is_some() {
            self.receive(child)?;
            if self.pending.is_some() || (self.queued == 0 && !self.camera_changed() && self.changes.is_empty()) { return Ok(()); }
        }
        let next = if self.seq == 0 { 1 } else if self.flags & 1 == 0 { 2 } else if self.queued != 0 { std::mem::take(&mut self.queued) }
            else if self.camera_changed() { 7 } else if !self.changes.is_empty() && self.flags & 1 != 0 { 8 } else { 2 };
        self.send(child, next)
    }

    /// Reads the reply to the request in flight, if it has arrived; never sends.
    fn receive(&mut self, child: &mut Child) -> io::Result<()> {
        if let Some((command, sent)) = self.pending {
            let pipe = child.stdout.as_mut().unwrap();
            let mut available = 0;
            // SAFETY: this is our child's stdout; only the byte count is requested.
            if unsafe { PeekNamedPipe(pipe.as_raw_handle(), null_mut(), 0, null_mut(), &mut available, null_mut()) } == 0 {
                return Err(io::Error::last_os_error());
            }
            if available < 24 {
                if sent.elapsed() >= START_TIMEOUT {
                    return Err(io::Error::other(t!("preview.control_timeout")));
                }
                return Ok(());
            }
            let mut bytes = [0; 24];
            pipe.read_exact(&mut bytes)?;
            let mut words = [0u32; 6];
            for (word, raw) in words.iter_mut().zip(bytes.chunks_exact(4)) {
                *word = u32::from_le_bytes(raw.try_into().unwrap());
            }
            if matches!(command, 8 | 9) && words[5] != 0 { self.requires_restart = true; }
            if command == 10 && words[5] != 0 { self.switch_failed = true; }
            if words[..4] != [Self::VERSION, self.seq, command, child.id()] || (words[5] != 0 && !matches!(command, 8 | 9 | 10)) {
                return Err(io::Error::other(t!("preview.protocol")));
            }
            self.flags = words[4];
            if command == 5 { self.sent_camera = None; }
            self.pending = None;
        }
        Ok(())
    }
}

struct Session {
    /// RO_PLUGINS_ONLY of the plugins running now, and the startup wiring PreviewScene and BenchmarkScene read once.
    only: String,
    wiring: String,
    job: OwnedHandle,
    child: Child,
    replay: Option<String>,
    gestures: gestures::Gestures,
    /// The holes in the container's window region, and the size it was made for.
    holes: (Vec<[i32; 4]>, [i32; 2]),
    container: Container,
    state: Snapshot,
    control: Control,
    bounds: [i32; 4],
    surface: Vec2,
    started: Instant,
    next_poll: Instant,
    embedded: bool,
    /// Since a Switch was sent, until the worker reports the new scene ready. A failure meanwhile (the worker or its
    /// host refused) is answered with a new worker, not shown.
    switching: bool,
    hidden: bool,
    stopping: Option<Instant>,
}

impl Session {
    fn start(frame: &eframe::Frame, exe: &Path, bounds: [i32; 4], preview: &mut Preview, hidden: bool) -> io::Result<Self> {
        let replay = preview.replay.clone();
        let dir = exe.parent().filter(|_| exe.is_absolute()).ok_or_else(|| io::Error::other(t!("preview.path")))?;
        if !ro_plugins_core::status::Processes::new().instances(exe).is_empty() {
            return Err(io::Error::other(t!("common.close_game_first")));
        }
        // The login screens fill the whole viewport (t_login.jpg, the wallpaper, the panels placed in quarters and
        // thirds of it), so they have the shape of the game's window. Render them at the player's resolution, as
        // the game does; show() then fits that surface into the panel without distorting it.
        let bounds = if replay.is_none() { let (width, height) = login_resolution(dir); [bounds[0], bounds[1], width, height] } else { bounds };
        let state = Snapshot::new(&scratch_root()?)?;
        let plan = match preview.plan.take() { Some(plan) => plan, None => Plan::read(dir, preview)? };
        let wiring = plan.wiring.clone();
        let only = snapshot(dir, preview, plan, state.path())?;
        let only_text = only.clone();
        let job = preview_job()?;
        let container = Container::new(frame, bounds, hidden)?;
        let gestures = gestures::Gestures::install(container.0)?;
        let mut command = Command::new(exe);
        command.arg("1rag1");
        for (key, value) in environment(dir, preview, state.path())? {
            match value {
                Some(value) => { command.env(key, value); }
                None => { command.env_remove(key); }
            }
        }
        if replay.is_some() {
            command.arg("Replay");
        }
        let child = command
            .current_dir(dir)
            .env("RO_PREVIEW_PARENT", (container.0 as usize).to_string())
            .env("RO_PREVIEW_PID", std::process::id().to_string())
            .env("RO_PREVIEW_STATE", state.path())
            .env("RO_PLUGINS_ONLY", &only)
            .env_remove("RO_PLUGINS_ON")
            .env_remove("RO_PLUGINS_OFF")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .creation_flags(CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP)
            .spawn()?;
        let started = Instant::now();
        let control = Control { camera: preview.camera, queued: if preview.provider.is_none() && replay.is_some() && std::env::var_os("RO_PREVIEW_AUTOPLAY").is_some() { 3 } else { 0 }, ..Control::default() };
        let session = Self { only: only_text, wiring, job, child, replay: preview.replay.clone(), gestures, holes: Default::default(), container, state, control, bounds,
            surface: Vec2::new(bounds[2] as f32, bounds[3] as f32), started, next_poll: started, embedded: false, switching: false, hidden, stopping: None };
        // SAFETY: both handles are owned by this session. Drop also terminates the child if assignment fails.
        if unsafe { AssignProcessToJobObject(session.job.as_raw_handle(), session.child.as_raw_handle()) } == 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(session)
    }

    /// Whether a preview of `group` can run here: the same group, or one asking for the renderer already in use.
    fn takes(&self, group: &str) -> bool {
        let driver = ["", "", "", "RendererDX12", "RendererOpenGL", "RendererVulkan"].get((self.control.flags >> 8) as usize).copied().unwrap_or_default();
        self.wiring == group || (!driver.is_empty() && group.replacen(&format!("|{driver}|"), "||", 1) == self.wiring)
    }

    /// Reuses this worker for `preview`: rewrites the snapshot and switch.txt, then asks the worker to switch at its
    /// next mode boundary. False when it cannot (not embedded yet, a request in flight, no replay scene); the caller
    /// then starts a new worker. A switch the host refuses (a restart-only plugin) ends the worker, which the caller
    /// sees as an exit and replaces.
    fn switch(&mut self, exe: &Path, preview: &mut Preview) -> io::Result<bool> {
        if !self.embedded || self.stopping.is_some() {
            return Ok(false);
        }
        // One request at a time: wait (bounded) for the reply in flight instead of giving up on the switch. A scene that
        // is restarting is no obstacle: the worker takes the switch once it is ready.
        let deadline = Instant::now() + Duration::from_millis(500);
        while self.control.pending.is_some() && Instant::now() < deadline {
            self.control.receive(&mut self.child)?;
            if self.control.pending.is_some() { std::thread::sleep(Duration::from_millis(5)); }
        }
        if self.control.pending.is_some() { return Ok(false); }
        let dir = exe.parent().ok_or_else(|| io::Error::other(t!("preview.path")))?;
        let plan = match preview.plan.take() { Some(plan) => plan, None => Plan::read(dir, preview)? };
        if !self.takes(&plan.wiring) {
            preview.plan = Some(plan);
            return Ok(false);
        }
        let only = snapshot(dir, preview, plan, self.state.path())?;
        let mut text = String::new();
        for (key, value) in environment(dir, preview, self.state.path())? {
            let value = value.map(|v| v.into_string().map_err(|_| io::Error::other(t!("preview.selection")))).transpose()?;
            if value.as_deref().is_some_and(|v| v.contains(['\r', '\n'])) { return Err(io::Error::other(t!("preview.selection"))); }
            text += &format!("{key}={}\n", value.unwrap_or_default());
        }
        text += &format!("PLUGINS={only}\n");
        let only = only.clone();
        fs::write(self.state.path().join("switch.txt"), text)?;
        self.control.camera = preview.camera;
        self.control.sent_camera = None;
        self.control.reset_view = false;
        self.control.changes.clear();
        self.control.requires_restart = false;
        self.control.send(&mut self.child, 10)?;
        // The scene being left was ready; only a reply from now on can say that the next one is.
        self.control.flags &= !1;
        self.replay = preview.replay.clone();
        self.only = only;
        self.embedded = false;
        self.switching = true;
        self.started = Instant::now();
        self.next_poll = self.started;
        Ok(true)
    }

    /// Cuts `holes` out of the container, and so out of the game's window in it.
    fn clip(&mut self, holes: Vec<[i32; 4]>, [_, _, width, height]: [i32; 4]) {
        let next = (holes, [width, height]);
        if self.holes.0.is_empty() && next.0.is_empty() || self.holes == next { return; }
        // SAFETY: our container; Windows owns the region once set, the temporary ones are deleted here.
        unsafe {
            let region = if next.0.is_empty() { null_mut() } else { CreateRectRgn(0, 0, width, height) };
            for &[left, top, right, bottom] in &next.0 {
                let hole = CreateRectRgn(left, top, right, bottom);
                CombineRgn(region, region, hole, RGN_DIFF);
                DeleteObject(hole);
            }
            if SetWindowRgn(self.container.0, region, 1) == 0 && !region.is_null() { DeleteObject(region); }
        }
        self.holes = next;
    }

    /// True when shutdown is complete or the grace period expired. Never wait on the game's UI thread here.
    fn update(&mut self, bounds: [i32; 4], close: bool) -> io::Result<bool> {
        let now = Instant::now();
        if !close && self.control.queued == 0 && self.control.changes.is_empty() && !self.control.camera_changed() && now < self.next_poll && self.bounds == bounds {
            return Ok(false);
        }
        if let Some(status) = self.child.try_wait()? {
            if close || self.stopping.is_some() {
                return Ok(true);
            }
            let log = fs::read_to_string(self.state.path().join("RoPluginHost.log")).unwrap_or_default();
            // The host's crash line names the module that faulted; it outranks any earlier failure.
            let reason = log.lines().rev().find(|line| line.starts_with("RoPluginHost: crashed:"))
                .or_else(|| log.lines().rev().find(|line| line.contains("failed") || line.contains("not found") ||
                    line.contains("invalid recording") || line.contains("incompatible") || line.contains("cannot ")))
                .unwrap_or(t!("preview.no_log"));
            return Err(io::Error::other(t!("preview.exit", status = status, reason = reason)));
        }
        self.next_poll = now + Duration::from_millis(if self.embedded { 100 } else { 15 });
        if let Some(stop) = self.stopping {
            return Ok(now >= stop + STOP_TIMEOUT);
        }
        let game = self.container.game(self.child.id());
        if close {
            let Some(game) = game else { return Ok(true) };
            if self.embedded && self.control.pending.is_none() && self.control.send(&mut self.child, 6).is_ok() {
                self.stopping = Some(now);
                return Ok(false);
            }
            // SAFETY: the verified game child takes no pointers in WM_CLOSE.
            if unsafe { PostMessageW(game, WM_CLOSE, 0, 0) } == 0 {
                return Ok(true);
            }
            self.stopping = Some(now);
            return Ok(false);
        }
        self.control.poll(&mut self.child)?;
        if self.control.switch_failed {
            return Err(io::Error::other(t!("preview.switch_failed")));
        }
        // The reply to the Switch itself says "not ready".
        if self.control.pending.is_none() && self.control.flags & 1 != 0 { self.switching = false; }
        let [x, y, width, height] = bounds;
        let flags = SWP_NOACTIVATE | SWP_NOZORDER;
        if self.bounds != bounds && width > 0 && height > 0 {
            // SAFETY: our UI thread owns this window. No z-order change or activation.
            if unsafe { SetWindowPos(self.container.0, null_mut(), x, y, width, height, flags) } == 0 {
                return Err(io::Error::last_os_error());
            }
            self.bounds = bounds;
        }
        let Some(game) = game else {
            if self.embedded || now >= self.started + START_TIMEOUT {
                return Err(io::Error::other(t!("preview.window_timeout")));
            }
            return Ok(false);
        };
        // The plugin only shows the child once the requested mode has initialized.
        if !self.embedded && (self.control.flags & 1 == 0 || (!self.hidden && unsafe { IsWindowVisible(game) } == 0)) {
            if now >= self.started + START_TIMEOUT {
                return Err(io::Error::other(t!("preview.scene_timeout")));
            }
            return Ok(false);
        }
        self.embedded = true;
        if self.control.pending.is_none() {
            self.next_poll = now + Duration::from_millis(500);
        }
        // The game can reset its own dimensions during startup. Compare actual borderless screen rectangles
        // on the slow poll as well as on manager resizes, without repeatedly issuing WM_SIZE when they match.
        let mut outer = RECT::default();
        let mut inner = RECT::default();
        // SAFETY: the output rectangles live through both calls and the target belongs to our child process.
        unsafe {
            if GetWindowRect(self.container.0, &mut outer) == 0 || GetWindowRect(game, &mut inner) == 0 {
                return Err(io::Error::last_os_error());
            }
            if (outer.left, outer.top, outer.right, outer.bottom) != (inner.left, inner.top, inner.right, inner.bottom)
                && SetWindowPos(game, null_mut(), 0, 0, self.bounds[2], self.bounds[3], flags | SWP_ASYNCWINDOWPOS) == 0
            {
                return Err(io::Error::last_os_error());
            }
        }
        Ok(false)
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn settings_select_the_native_surface_that_displays_them() {
        for (plugin, key, scene) in [
            ("InputLimits", "CharacterName", "login"), ("InputLimits", "GuildNameSpaces", "interface"),
            ("BalloonText", "CharInfoBorderColor", "login"), ("BalloonText", "TooltipBorderColor", "interface"),
            ("HideFeatures", "GravityImages", "login"), ("HideFeatures", "CashShop", "interface"),
            ("EnhancedWater", "Refraction", "pool"), ("EnhancedWater", "Foam", "lagoon"),
            ("RealTimeShadows", "NormalRadius", "coast"), ("RealTimeShadows", "Contact", "village"),
            ("Critters", "Embers", "torch"), ("Critters", "Dragonflies", "pool"), ("Critters", "Splashes", "pool"),
            ("Critters", "CaveDrips", "cave"), ("Critters", "Underwater", "underwater"), ("Critters", "Pollen", "meadow"),
        ] {
            assert_eq!(super::setting_scene(plugin, key), Some(scene));
            let preview = super::Preview::scene(plugin, scene, &Default::default()).unwrap();
            assert_eq!(preview.replay.is_none(), scene == "login");
        }
    }
    use super::*;

    #[test]
    fn only_abandoned_snapshots_are_reclaimed() {
        let root = tempfile::tempdir().unwrap();
        let active = Snapshot::new(root.path()).unwrap();
        let abandoned = Snapshot::new(root.path()).unwrap();
        let stale = abandoned.directory.keep();
        drop(abandoned._lease);
        let unrelated = root.path().join("ro-preview-unrelated");
        fs::create_dir(&unrelated).unwrap();
        let _next = Snapshot::new(root.path()).unwrap();
        assert!(active.path().is_dir());
        assert!(unrelated.is_dir());
        assert!(!stale.exists());
    }
}
impl Drop for Session {
    fn drop(&mut self) {
        // Forced shutdown (startup failure, unresponsive game or manager teardown). Stop the game before
        // destroying its parent, with a bounded wait; the job also covers any remaining descendants.
        if !matches!(self.child.try_wait(), Ok(Some(_))) {
            let _ = self.child.kill();
            // SAFETY: the process handle remains owned by Child until after this call.
            unsafe { WaitForSingleObject(self.child.as_raw_handle(), 500) };
        }
        // A worker that crashed or was stopped while its plugin held the cursor cannot free it. Only while the manager
        // is in front: otherwise the clip is another program's.
        // SAFETY: our own container and its parent; no pointer is passed.
        unsafe { if GetForegroundWindow() == GetParent(self.container.0) { ClipCursor(null()); } }
    }
}
