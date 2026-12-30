//! The last picture of each plugin's live scene, kept between runs: a client takes seconds to start, the picture is there
//! at once. Files are read and written on threads.

use std::collections::BTreeSet;
use std::fs;
use std::hash::{DefaultHasher, Hash, Hasher};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{self, Receiver};
use std::time::{Duration, Instant};

use eframe::egui::{self, ColorImage, TextureHandle, TextureOptions, ViewportId};

use super::{media, preview};

/// How long a scene plays before its picture is taken: by then its characters and effects are there.
const SETTLE: Duration = Duration::from_millis(1500);

#[derive(Default)]
pub(super) struct Stills {
    /// The picture on screen or on its way, with its file.
    file: PathBuf,
    loading: Option<Receiver<ColorImage>>,
    texture: Option<TextureHandle>,
    /// The preview playing, and since when.
    playing: Option<(u64, Instant)>,
    /// The pictures taken in this run.
    taken: BTreeSet<PathBuf>,
}

/// One file for each client and plugin.
fn file(exe: &Path, plugin: &str) -> PathBuf {
    let mut client = DefaultHasher::new();
    exe.hash(&mut client);
    std::env::temp_dir().join("ro-plugins-preview-state").join("pictures").join(format!("{plugin}-{:016x}.png", client.finish()))
}

fn write(path: &Path, image: &ColorImage) -> image::ImageResult<()> {
    let directory = path.parent().unwrap_or(Path::new("."));
    fs::create_dir_all(directory)?;
    let [width, height] = image.size;
    let pixels: Vec<u8> = image.pixels.iter().flat_map(|pixel| [pixel.r(), pixel.g(), pixel.b()]).collect();
    // Complete or not there: another manager can read it at any time.
    let part = path.with_extension(format!("{}.part", std::process::id()));
    let written = image::save_buffer_with_format(&part, &pixels, width as u32, height as u32, image::ColorType::Rgb8, image::ImageFormat::Png)
        .and_then(|()| Ok(fs::rename(&part, path)?));
    if written.is_err() { let _ = fs::remove_file(&part); }
    written
}

impl Stills {
    /// The picture of `plugin`'s scene, once it is read; none when there is none.
    pub(super) fn of(&mut self, ctx: &egui::Context, exe: &Path, plugin: &str) -> Option<TextureHandle> {
        let file = file(exe, plugin);
        if self.file != file {
            (self.texture, self.file) = (None, file.clone());
            let (send, result) = mpsc::channel();
            let ctx = ctx.clone();
            let max_side = ctx.input(|input| input.max_texture_side) as u32;
            self.loading = std::thread::Builder::new().name("preview picture".into()).spawn(move || {
                if let Ok(image) = media::decode(&file, max_side) && send.send(image).is_ok() { ctx.request_repaint_of(ViewportId::ROOT); }
            }).ok().map(|_| result);
        }
        if let Some(image) = self.loading.as_ref().and_then(|loading| loading.try_recv().ok()) {
            self.texture = Some(ctx.load_texture("last preview", image, TextureOptions::LINEAR));
            self.loading = None;
        }
        self.texture.clone()
    }

    /// Takes the picture of `plugin`'s scene once in a run, after it has played for a moment.
    pub(super) fn keep(&mut self, ctx: &egui::Context, exe: &Path, plugin: &str, live: &preview::Preview) {
        let file = file(exe, plugin);
        if live.alone() || self.taken.contains(&file) { return; }
        let since = match self.playing {
            Some((id, since)) if id == live.id() => since,
            _ => { self.playing = Some((live.id(), Instant::now())); Instant::now() }
        };
        let rest = SETTLE.saturating_sub(since.elapsed());
        if !rest.is_zero() { return ctx.request_repaint_after(rest); }
        let Some(image) = live.picture() else { return };
        self.taken.insert(file.clone());
        // One colour: Windows had nothing to print.
        if image.pixels.iter().all(|pixel| *pixel == image.pixels[0]) { return; }
        let _ = std::thread::Builder::new().name("preview picture".into()).spawn(move || {
            if let Err(error) = write(&file, &image) { eprintln!("Preview picture: {}: {error}", file.display()); }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_picture_comes_back_as_it_was() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("pictures").join("Grass.png");
        let image = ColorImage::from_rgb([2, 1], &[10, 20, 30, 200, 100, 0]);
        write(&path, &image).unwrap();
        assert_eq!(media::decode(&path, 64).unwrap().pixels, image.pixels);
        assert_eq!(fs::read_dir(path.parent().unwrap()).unwrap().count(), 1);
    }
}
