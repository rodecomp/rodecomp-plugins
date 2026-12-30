//! Static plugin previews. Only the current image (or pair) lives on the GPU. Decode one file at a time, even
//! when scrolling quickly through a gallery, and wake the window on completion rather than polling every frame.

mod audio;
mod benchmark;
mod video;

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{self, Receiver, TryRecvError};

use eframe::egui::{
    self, Align2, Color32, ColorImage, CursorIcon, FontId, Rect, Sense, TextureHandle, TextureId, Ui, Vec2, ViewportId,
    pos2, vec2,
};
use image::{DynamicImage, ImageDecoder, ImageReader};
use ro_plugins_core::manifest::{Manifest, Preview};
use ro_plugins_core::settings::{Kind, Value};

use super::{setting_text, theme};
use crate::i18n;

type Drafts = BTreeMap<(String, String), Value>;

#[derive(Default)]
pub(super) struct Media {
    plugin: PathBuf,
    tab: usize,
    page: usize,
    view: View,
    textures: BTreeMap<String, Result<TextureHandle, String>>,
    loading: Option<Load>,
    video: video::Video,
    audio: audio::Audio,
    benchmark: benchmark::Benchmark,
}

struct Load {
    plugin: PathBuf,
    file: String,
    result: Receiver<Result<ColorImage, String>>,
}

pub(super) fn decode(path: &Path, max_side: u32) -> image::ImageResult<ColorImage> {
    let mut limits = image::Limits::default();
    limits.max_image_width = Some(max_side);
    limits.max_image_height = Some(max_side);
    // Bound the converted texture too: an 8-bit grayscale input can grow fourfold.
    limits.max_alloc = Some(128 * 1024 * 1024);
    let mut reader = ImageReader::open(path)?;
    reader.limits(limits.clone());
    let decoder = reader.into_decoder()?;
    let (width, height) = decoder.dimensions();
    limits.reserve((u64::from(width) * u64::from(height) * 4).max(decoder.total_bytes()))?;
    let size = [width as usize, height as usize];
    Ok(match DynamicImage::from_decoder(decoder)? {
        DynamicImage::ImageRgb8(rgb) => ColorImage::from_rgb(size, &rgb),
        DynamicImage::ImageLuma8(gray) => ColorImage::from_gray(size, &gray),
        image => ColorImage::from_rgba_unmultiplied(size, &image.into_rgba8()),
    })
}

impl Load {
    fn start(ctx: &egui::Context, manifest: &Manifest, file: &str) -> Result<Self, String> {
        let path = manifest.preview_path(file)?;
        let ctx = ctx.clone();
        let max_side = ctx.input(|input| input.max_texture_side) as u32;
        let (send, result) = mpsc::channel();
        std::thread::Builder::new().name("preview image".into()).spawn(move || {
            let image = decode(&path, max_side).map_err(|error| error.to_string());
            if send.send(image).is_ok() {
                ctx.request_repaint_of(ViewportId::ROOT);
            }
        }).map_err(|error| error.to_string())?;
        Ok(Self { plugin: manifest.path.clone(), file: file.to_owned(), result })
    }
}

fn title(preview: &Preview) -> Option<&'static str> {
    match preview {
        Preview::Image { .. } => Some(t!("preview.image")),
        Preview::Comparison { .. } => Some(t!("preview.comparison")),
        Preview::Gallery { .. } => Some(t!("preview.gallery")),
        Preview::Variants { .. } => Some(t!("preview.variants")),
        Preview::Video { .. } => Some(t!("preview.video")),
        Preview::AnimatedComparison { .. } => Some(t!("preview.animated")),
        Preview::Audio { .. } => Some(t!("preview.audio")),
        Preview::Benchmark { .. } => Some(t!("preview.benchmark")),
        Preview::Live { .. } | Preview::Runtime => None,
    }
}

impl Media {
    pub(super) fn show(&mut self, ui: &mut Ui, manifest: &Manifest, drafts: &Drafts) {
        let Some(first) = manifest.previews.iter().position(|preview| title(preview).is_some()) else {
            *self = Self::default();
            return;
        };
        if self.plugin != manifest.path || manifest.previews.get(self.tab).and_then(title).is_none() {
            *self = Self { plugin: manifest.path.clone(), tab: first, loading: self.loading.take(), ..Self::default() };
        }
        ui.add_space(18.0);
        let mut zoom = 1.0;
        ui.horizontal_wrapped(|ui| {
            ui.spacing_mut().interact_size = vec2(34.0, 34.0);
            let previous = self.tab;
            if manifest.previews.iter().filter_map(title).nth(1).is_none() {
                ui.strong(t!("preview.title"));
            } else {
                for (index, preview) in manifest.previews.iter().enumerate() {
                    if let Some(label) = title(preview) {
                        ui.selectable_value(&mut self.tab, index, label);
                    }
                }
            }
            if self.tab != previous {
                self.page = 0;
                self.view = View::default();
                self.video = video::Video::default();
                self.audio = audio::Audio::default();
                self.benchmark = benchmark::Benchmark::default();
                self.textures.clear();
            }
            if matches!(manifest.previews[self.tab], Preview::Audio { .. } | Preview::Benchmark { .. }) {
                return;
            }
            ui.separator();
            if ui.button("−").on_hover_text(t!("preview.zoom_out")).clicked() {
                zoom = 0.8;
            }
            if ui.button("+").on_hover_text(t!("preview.zoom_in")).clicked() {
                zoom = 1.25;
            }
            if ui.button("1:1").on_hover_text(t!("preview.pixels")).clicked() {
                self.view.zoom = Some(1.0);
                self.view.pan = Vec2::ZERO;
            }
            if ui.button(t!("preview.reset")).clicked() {
                self.view = View::default();
            }
        });

        let (file, after) = match &manifest.previews[self.tab] {
            Preview::Image { source } => (source.as_str(), None),
            Preview::Comparison { before, after } => {
                ui.weak(t!("preview.compare_hint"));
                (before.as_str(), Some(after.as_str()))
            }
            Preview::Gallery { images } => {
                let count = images.len();
                self.page = self.page.min(count - 1);
                ui.horizontal(|ui| {
                    let previous = self.page;
                    if ui.add_enabled(count > 1, egui::Button::new(t!("preview.previous"))).clicked() {
                        self.page = (self.page + count - 1) % count;
                    }
                    ui.label(format!("{} / {count}", self.page + 1));
                    if ui.add_enabled(count > 1, egui::Button::new(t!("preview.next"))).clicked() {
                        self.page = (self.page + 1) % count;
                    }
                    if self.page != previous {
                        self.view = View::default();
                        ui.ctx().request_repaint();
                    }
                });
                (images[self.page].as_str(), None)
            }
            Preview::Variants { setting, variants } => {
                let Some(file) = variant(ui, manifest, drafts, setting, variants) else {
                    self.textures.clear();
                    self.loading = None;
                    ui.weak(t!("preview.missing"));
                    return;
                };
                (file, None)
            }
            preview @ (Preview::Video { .. } | Preview::AnimatedComparison { .. }) => {
                return self.video.show(ui, manifest, preview, &mut self.view, zoom);
            }
            Preview::Audio { before, after } => return self.audio.show(ui, manifest, before, after),
            Preview::Benchmark { source } => return self.benchmark.show(ui, manifest, source),
            Preview::Live { .. } | Preview::Runtime => return,
        };
        let width = ui.available_width();
        let height = (width * 9.0 / 16.0).min(ui.ctx().content_rect().height() * 0.48);
        let (canvas, response) = ui.allocate_exact_size(vec2(width, height), Sense::click_and_drag());
        if !canvas.is_positive() || !ui.is_rect_visible(canvas) {
            return;
        }
        ui.painter().rect_filled(canvas, 0.0, theme::CHROME);
        match self.pictures(ui.ctx(), manifest, file, after) {
            Ok(Some(pictures)) => self.view.paint(ui, canvas, response, pictures, zoom),
            Ok(None) => {
                ui.painter().text(canvas.center(), Align2::CENTER_CENTER, t!("preview.loading"), FontId::proportional(14.0), theme::MUTED);
            }
            Err(error) => {
                let mut status = ui.new_child(egui::UiBuilder::new().max_rect(canvas.shrink(12.0)));
                status.vertical_centered(|ui| {
                    ui.colored_label(theme::RED, error);
                    if ui.button(t!("preview.retry")).clicked() {
                        self.textures.clear();
                        ui.ctx().request_repaint();
                    }
                });
            }
        }
    }

    fn pictures(&mut self, ctx: &egui::Context, manifest: &Manifest, file: &str, after: Option<&str>) -> Result<Option<Pictures>, String> {
        let needed = |name: &str| name == file || Some(name) == after;
        self.textures.retain(|name, _| needed(name));
        if let Some(load) = self.loading.take() {
            let result = match load.result.try_recv() {
                Err(TryRecvError::Empty) => {
                    self.loading = Some(load);
                    return Ok(None);
                }
                Err(error) => Err(error.to_string()),
                Ok(result) => result,
            };
            if load.plugin == manifest.path && needed(&load.file) {
                let options = egui::TextureOptions { magnification: egui::TextureFilter::Nearest, ..egui::TextureOptions::LINEAR };
                let texture = result.map(|image| ctx.load_texture(load.file.clone(), image, options));
                self.textures.insert(load.file, texture);
            }
        }
        let Some((before, pixels)) = self.picture(ctx, manifest, file)? else { return Ok(None) };
        let after = if let Some(name) = after {
            let Some((id, size)) = self.picture(ctx, manifest, name)? else { return Ok(None) };
            if size != pixels {
                return Err(t!("preview.mismatch").to_owned());
            }
            Some(id)
        } else {
            None
        };
        Ok(Some(Pictures { pixels, before, after }))
    }

    fn picture(&mut self, ctx: &egui::Context, manifest: &Manifest, file: &str) -> Result<Option<(TextureId, Vec2)>, String> {
        let texture = match self.textures.get(file) {
            Some(texture) => texture,
            None => match Load::start(ctx, manifest, file) {
                Ok(load) => {
                    self.loading = Some(load);
                    return Ok(None);
                }
                Err(error) => self.textures.entry(file.to_owned()).or_insert(Err(error)),
            },
        };
        let image = texture.as_ref().map_err(|error| t!("preview.error", file = file, error = error))?;
        Ok(Some((image.id(), image.size_vec2())))
    }
}

/// The same unsaved value and translated caption as the choice cards below the preview.
fn variant<'a>(ui: &mut Ui, manifest: &Manifest, drafts: &Drafts, key: &str, variants: &'a BTreeMap<String, String>) -> Option<&'a str> {
    let setting = manifest.setting(key)?;
    let Kind::Enum(choices) = &setting.kind else { return None };
    let draft = drafts.iter().find(|((plugin, key), _)| *plugin == manifest.name && *key == setting.key);
    let value = draft.map_or_else(|| setting.current(), |(_, value)| value).as_str()?;
    let choice = choices.iter().find(|choice| choice.value == value)?;
    let label = setting_text(&manifest.name, &setting.key, "label", &setting.label);
    let choice_key = format!("{}.{}.{}.label", manifest.name, setting.key, i18n::choice_key(value));
    let caption = i18n::plugin_text(&choice_key, &choice.label);
    ui.label(format!("{label}: {caption}"));
    variants.get(value).map(String::as_str)
}

struct Pictures {
    pixels: Vec2,
    before: TextureId,
    after: Option<TextureId>,
}

struct View {
    /// Physical screen pixels per source pixel; None follows the available area.
    zoom: Option<f32>,
    pan: Vec2,
    split: f32,
    dragging_divider: bool,
}

impl Default for View {
    fn default() -> Self {
        Self { zoom: None, pan: Vec2::ZERO, split: 0.5, dragging_divider: false }
    }
}

impl View {
    fn paint(&mut self, ui: &Ui, canvas: Rect, response: egui::Response, pictures: Pictures, factor: f32) {
        let scale = ui.pixels_per_point();
        let fit = (canvas.size() / pictures.pixels).min_elem() * scale;
        let mut zoom = self.zoom.unwrap_or(fit);
        if factor != 1.0 {
            let new_zoom = (zoom * factor).clamp(fit.min(1.0), fit.max(16.0));
            self.pan *= new_zoom / zoom;
            self.zoom = (new_zoom != fit).then_some(new_zoom);
            zoom = new_zoom;
        }
        if response.double_clicked() {
            *self = Self::default();
            zoom = fit;
        }
        let size = pictures.pixels * (zoom / scale);
        let limit = ((size - canvas.size()) * 0.5).max(Vec2::ZERO);
        let visible = Rect::from_center_size(canvas.center(), size.min(canvas.size()));
        let comparison = pictures.after.is_some() && !ui.ctx().input(|input| input.modifiers.shift);
        let divider = visible.left() + visible.width() * self.split;
        let near_divider = |pos: egui::Pos2| comparison && (limit == Vec2::ZERO || (pos.x - divider).abs() <= 12.0);
        if response.drag_started() {
            self.dragging_divider = ui.ctx().input(|input| input.pointer.press_origin()).is_some_and(near_divider);
        }
        if response.dragged() {
            if self.dragging_divider {
                if let Some(pointer) = response.interact_pointer_pos() {
                    self.split = ((pointer.x - visible.left()) / visible.width()).clamp(0.0, 1.0);
                }
            } else {
                self.pan += response.drag_delta();
            }
        }
        if response.hovered() || response.dragged() {
            let dividing = if response.dragged() { self.dragging_divider } else { response.hover_pos().is_some_and(near_divider) };
            if dividing {
                ui.ctx().set_cursor_icon(CursorIcon::ResizeHorizontal);
            } else if limit != Vec2::ZERO {
                ui.ctx().set_cursor_icon(if response.dragged() { CursorIcon::Grabbing } else { CursorIcon::Grab });
            }
        }
        self.pan = self.pan.clamp(-limit, limit);
        let rect = image_rect(canvas, size, self.pan, scale);
        let painter = ui.painter().with_clip_rect(canvas);
        let uv = Rect::from_min_max(pos2(0.0, 0.0), pos2(1.0, 1.0));
        if let Some(after) = pictures.after.filter(|_| comparison) {
            let x = visible.left() + self.split * visible.width();
            let mut left = visible;
            left.set_right(x);
            let mut right = visible;
            right.set_left(x);
            painter.with_clip_rect(left).image(pictures.before, rect, uv, Color32::WHITE);
            painter.with_clip_rect(right).image(after, rect, uv, Color32::WHITE);
            caption(&painter, left, Align2::LEFT_TOP, t!("preview.before"));
            caption(&painter, right, Align2::RIGHT_TOP, t!("preview.after"));
            painter.vline(x, visible.y_range(), (3.0, Color32::BLACK));
            painter.vline(x, visible.y_range(), (1.5, Color32::WHITE));
            painter.circle_filled(pos2(x, visible.center().y), 7.0, theme::ACCENT);
        } else {
            painter.image(pictures.before, rect, uv, Color32::WHITE);
            if pictures.after.is_some() {
                caption(&painter, visible, Align2::LEFT_TOP, t!("preview.before"));
            }
        }
    }
}

/// Snap the shared origin, not each half, so 1:1 remains exact at fractional display scaling.
fn image_rect(canvas: Rect, size: Vec2, pan: Vec2, scale: f32) -> Rect {
    let origin = canvas.center().to_vec2() + pan - size * 0.5;
    Rect::from_min_size(((origin * scale).round() / scale).to_pos2(), size)
}

fn caption(painter: &egui::Painter, area: Rect, align: Align2, text: &str) {
    let label = painter.layout_no_wrap(text.to_owned(), FontId::new(13.0, theme::semibold()), Color32::WHITE);
    if area.width() >= label.size().x + 24.0 && area.height() >= label.size().y + 24.0 {
        let rect = align.align_size_within_rect(label.size(), area.shrink(12.0));
        painter.rect_filled(rect.expand2(vec2(6.0, 3.0)), 4.0, Color32::from_black_alpha(180));
        painter.galley(rect.min, label, Color32::WHITE);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn original_pixels_stay_aligned_after_panning_at_fractional_dpi() {
        let canvas = Rect::from_min_size(pos2(10.3, 100.25), vec2(611.0, 343.0));
        let pixels = vec2(1537.0, 801.0);
        for scale in [1.0, 1.25, 1.5, 2.0] {
            let rect = image_rect(canvas, pixels / scale, vec2(-22.4, 17.1), scale);
            let start = rect.min.to_vec2() * scale;
            let end = rect.max.to_vec2() * scale;
            assert!((start - start.round()).length() < 0.001);
            assert!((end - start - pixels).length() < 0.001);
        }
    }

    #[test]
    fn unmapped_draft_hides_saved_variant_until_discarded() {
        let manifest = Manifest::parse(Path::new("Example.toml"), r#"
name = "Example"
category = "Interface"
version = "1.0.0"
[settings.Style]
type = "enum"
values = ["Plain", "Bright", "Dark"]
default = "Plain"
value = "Bright"
[[preview]]
type = "variants"
setting = "Style"
[preview.variants]
Plain = "preview/plain.png"
Bright = "preview/bright.webp"
"#).unwrap();
        let Preview::Variants { setting, variants } = &manifest.previews[0] else { unreachable!() };
        egui::__run_test_ui(|ui| {
            let mut drafts = Drafts::new();
            drafts.insert(("Other".into(), "Style".into()), Value::Str("Plain".into()));
            let key = (manifest.name.clone(), setting.clone());
            drafts.insert(key.clone(), Value::Str("Dark".into()));
            assert_eq!(variant(ui, &manifest, &drafts, setting, variants), None);
            drafts.remove(&key);
            assert_eq!(variant(ui, &manifest, &drafts, setting, variants), Some("preview/bright.webp"));
        });
    }
}
