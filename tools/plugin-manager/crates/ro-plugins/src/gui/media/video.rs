//! Silent MP4 previews. One FFmpeg filter graph samples both clips on the same timeline and stacks
//! the frames for transport only. The UI always receives a complete pair or neither half.

use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdout, Command, Stdio};
use std::sync::{Arc, Mutex, mpsc};
use std::time::{Duration, Instant};

use eframe::egui::{self, ColorImage, TextureHandle};
use ro_plugins_core::manifest::{Manifest, Preview};

use super::{Pictures, View, theme};

const FPS: usize = 30;
const PERIOD: Duration = Duration::from_nanos(1_000_000_000 / FPS as u64);

#[derive(Clone, Copy, Debug)]
struct Clip {
    size: [usize; 2],
    frames: usize,
}

fn invalid() -> String {
    t!("preview.video_invalid").to_owned()
}

impl Clip {
    fn parse(output: &str, max_side: usize) -> Result<Self, String> {
        let field = |key| output.lines().filter_map(|line| line.split_once('=')).find(|(name, _)| *name == key).map(|(_, value)| value);
        let dimension = |key| {
            field(key).and_then(|v| v.parse::<usize>().ok()).filter(|v| (1..=1920.min(max_side)).contains(v)).ok_or_else(invalid)
        };
        let size = [dimension("width")?, dimension("height")?];
        let seconds = field("duration").and_then(|v| v.parse::<f64>().ok()).ok_or_else(invalid)?;
        // ffprobe prints microseconds. A rounded-up 2/30 s (0.066667) must not request a third frame.
        let frames = ((seconds - 0.000_000_5) * FPS as f64).ceil();
        if size[0] * size[1] > 1920 * 1080 || !(1.0..=u32::MAX as f64).contains(&frames) {
            return Err(invalid());
        }
        Ok(Self { size, frames: frames as usize })
    }

    fn paired(self, other: Self) -> Result<Self, String> {
        if self.size != other.size {
            return Err(t!("preview.mismatch").to_owned());
        }
        Ok(Self { frames: self.frames.min(other.frames), ..self })
    }
}

fn command(program: &str) -> Command {
    let mut cmd = Command::new(program);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(windows_sys::Win32::System::Threading::CREATE_NO_WINDOW);
    }
    cmd.stdin(Stdio::null()).stderr(Stdio::null()).stdout(Stdio::piped());
    cmd.args(["-v", "error", "-max_alloc", "67108864"]);
    cmd
}

fn input(cmd: &mut Command, path: &Path) {
    // Force the MP4 demuxer rather than allowing a renamed playlist or an external data reference.
    cmd.args(["-protocol_whitelist", "file", "-f", "mov", "-enable_drefs", "0", "-threads", "2", "-i"]).arg(path);
}

// A blocked pipe read must be interruptible even if the decoder has not produced a single frame.
// Never hold this lock across process creation, I/O or wait. Only the worker reaps its child.
#[derive(Default)]
struct Process {
    child: Option<Child>,
    cancelled: bool,
}

type Control = Arc<Mutex<Process>>;

fn run<T>(control: &Control, cmd: &mut Command, read: impl FnOnce(ChildStdout) -> Result<T, String>) -> Result<T, String> {
    if control.lock().unwrap().cancelled {
        return Err(String::new());
    }
    let mut child = cmd.spawn().map_err(|error| match error.kind() {
        io::ErrorKind::NotFound => t!("preview.video_decoder").to_owned(),
        _ => error.to_string(),
    })?;
    let stdout = child.stdout.take().unwrap();
    let mut state = control.lock().unwrap();
    if state.cancelled {
        drop(state);
        let _ = child.kill();
        let _ = child.wait();
        return Err(String::new());
    }
    state.child = Some(child);
    drop(state);
    let result = read(stdout);
    let mut child = control.lock().unwrap().child.take().unwrap();
    let _ = child.kill();
    let _ = child.wait();
    result
}

fn probe(control: &Control, path: &Path, max_side: usize) -> Result<Clip, String> {
    let mut cmd = command("ffprobe");
    cmd.args(["-select_streams", "v:0", "-show_entries", "stream=width,height,duration", "-of", "default=nw=1"]);
    input(&mut cmd, path);
    run(control, &mut cmd, |stdout| {
        let mut text = String::new();
        stdout.take(1024).read_to_string(&mut text).map_err(|_| invalid())?;
        Clip::parse(&text, max_side)
    })
}

struct Frame {
    before: ColorImage,
    after: Option<ColorImage>,
}

fn read_frame(reader: &mut impl Read, size: [usize; 2], scratch: &mut [u8], pair: bool) -> Result<Frame, String> {
    let mut image = || -> Result<ColorImage, String> {
        reader.read_exact(scratch).map_err(|_| invalid())?;
        Ok(ColorImage::from_rgb(size, scratch))
    };
    Ok(Frame { before: image()?, after: pair.then(image).transpose()? })
}

enum Event {
    Info(Clip),
    Frame(Frame),
    Error(String),
}

struct Request {
    source: PathBuf,
    after: Option<PathBuf>,
    poster: Option<PathBuf>,
    clip: Option<Clip>,
    start: usize,
    playing: bool,
    max_side: usize,
}

impl Request {
    fn decode(self, control: &Control, send: &impl Fn(Event) -> Result<(), String>) -> Result<(), String> {
        let poster = self.poster.and_then(|path| super::decode(&path, self.max_side as u32).ok());
        let has_poster = poster.is_some();
        if let Some(before) = poster {
            send(Event::Frame(Frame { before, after: None }))?;
        }
        let clip = match self.clip {
            Some(clip) => clip,
            None => {
                let mut clip = probe(control, &self.source, self.max_side)?;
                if let Some(after) = &self.after {
                    clip = clip.paired(probe(control, after, self.max_side)?)?;
                }
                send(Event::Info(clip))?;
                clip
            }
        };
        if has_poster {
            return Ok(());
        }
        let [w, h] = clip.size;
        let mut cmd = command("ffmpeg");
        cmd.args(["-nostdin", "-xerror", "-filter_complex_threads", "1"]);
        let mut add = |path: &Path| {
            cmd.arg("-noautorotate");
            input(&mut cmd, path);
        };
        add(&self.source);
        // Sample before trimming: even a seek into the last long-held frame of a low-rate clip
        // must return a picture. Scaling pins the pipe layout across mid-stream resolution changes.
        let filter = format!("fps={FPS}:start_time=0:round=up,trim=start_frame={},scale={w}:{h},format=rgb24", self.start);
        let graph = if let Some(after) = &self.after {
            add(after);
            format!("[0:v:0]{filter}[a];[1:v:0]{filter}[b];[a][b]vstack=shortest=1[out]")
        } else {
            format!("[0:v:0]{filter}[out]")
        };
        let count = if self.playing { clip.frames - self.start } else { 1 };
        cmd.args(["-filter_complex", &graph, "-map", "[out]", "-an", "-sn", "-dn", "-threads", "1", "-frames:v"])
            .arg(count.to_string()).args(["-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"]);
        run(control, &mut cmd, |mut stdout| {
            let mut scratch = vec![0; w * h * 3];
            for _ in 0..count {
                send(Event::Frame(read_frame(&mut stdout, clip.size, &mut scratch, self.after.is_some())?))?;
            }
            Ok(())
        })
    }
}

struct Decoder {
    control: Control,
    events: mpsc::Receiver<Event>,
    next: usize,
    deadline: Option<Instant>,
}

impl Decoder {
    fn start(ctx: &egui::Context, request: Request) -> Result<Self, String> {
        let (sender, events) = mpsc::sync_channel(1);
        let control = Control::default();
        let worker = control.clone();
        let ctx = ctx.clone();
        let next = request.start;
        std::thread::Builder::new().name("preview video".into()).spawn(move || {
            let send = |event| {
                sender.send(event).map_err(|_| String::new())?;
                ctx.request_repaint_of(egui::ViewportId::ROOT);
                Ok(())
            };
            if let Err(error) = request.decode(&worker, &send) {
                let _ = send(Event::Error(error));
            }
        }).map_err(|error| error.to_string())?;
        Ok(Self { control, events, next, deadline: None })
    }
}

impl Drop for Decoder {
    fn drop(&mut self) {
        let mut state = self.control.lock().unwrap();
        state.cancelled = true;
        if let Some(child) = &mut state.child {
            let _ = child.kill();
        }
    }
}

#[derive(Default)]
pub(super) struct Video {
    decoder: Option<Decoder>,
    clip: Option<Clip>,
    before: Option<TextureHandle>,
    after: Option<TextureHandle>,
    error: Option<String>,
    position: usize,
    playing: bool,
    looping: bool,
    seek: Option<usize>,
}

fn upload(ctx: &egui::Context, texture: &mut Option<TextureHandle>, frame: ColorImage) {
    let options = egui::TextureOptions { magnification: egui::TextureFilter::Nearest, ..egui::TextureOptions::LINEAR };
    match texture {
        Some(handle) => handle.set(frame, options),
        None => *texture = Some(ctx.load_texture("preview video", frame, options)),
    }
}

impl Video {
    fn start(&mut self, ctx: &egui::Context, manifest: &Manifest, preview: &Preview) -> Result<(), String> {
        let (source, after, poster) = match preview {
            Preview::Video { source, poster } => (source, None, poster.as_deref()),
            Preview::AnimatedComparison { before, after } => (before, Some(manifest.preview_path(after)?), None),
            _ => unreachable!(),
        };
        let request = Request {
            source: manifest.preview_path(source)?,
            after,
            poster: poster.filter(|_| self.clip.is_none()).and_then(|file| manifest.preview_path(file).ok()),
            clip: self.clip,
            start: self.position,
            playing: self.playing,
            max_side: ctx.input(|input| input.max_texture_side),
        };
        self.decoder = Some(Decoder::start(ctx, request)?);
        Ok(())
    }

    fn poll(&mut self, ctx: &egui::Context) -> Result<(), String> {
        let Some(decoder) = &mut self.decoder else { return Ok(()) };
        let now = Instant::now();
        if let Some(deadline) = decoder.deadline {
            if deadline > now {
                ctx.request_repaint_after(deadline - now);
                return Ok(());
            }
            if self.clip.is_some_and(|clip| decoder.next == clip.frames) {
                self.decoder = None;
                self.playing = self.looping;
                ctx.request_repaint();
                if self.looping {
                    self.position = 0;
                }
                return Ok(());
            }
        }
        loop {
            match decoder.events.try_recv() {
                Ok(Event::Info(clip)) => self.clip = Some(clip),
                Ok(Event::Frame(frame)) => {
                    upload(ctx, &mut self.before, frame.before);
                    if let Some(after) = frame.after {
                        upload(ctx, &mut self.after, after);
                    }
                    self.position = decoder.next;
                    if self.playing {
                        decoder.next += 1;
                        let deadline = decoder.deadline.unwrap_or(now).max(now - PERIOD) + PERIOD;
                        decoder.deadline = Some(deadline);
                        ctx.request_repaint_after(deadline - now);
                        return Ok(());
                    }
                }
                Ok(Event::Error(error)) => return Err(error),
                Err(mpsc::TryRecvError::Empty) => break,
                Err(mpsc::TryRecvError::Disconnected) => {
                    self.decoder = None;
                    break;
                }
            }
        }
        Ok(())
    }

    pub(super) fn show(&mut self, ui: &mut egui::Ui, manifest: &Manifest, preview: &Preview, view: &mut View, zoom: f32) {
        let mut restart = false;
        if let Some(error) = &self.error {
            ui.colored_label(theme::RED, error);
            if ui.button(t!("preview.retry")).clicked() {
                *self = Self::default();
            }
        } else {
            ui.horizontal_wrapped(|ui| {
                let label = if self.playing { t!("preview.pause") } else { t!("preview.play") };
                if ui.add_enabled(self.clip.is_some(), egui::Button::new(label)).clicked() {
                    self.playing = !self.playing;
                    self.decoder = None;
                    if self.playing && self.clip.is_some_and(|clip| self.position + 1 == clip.frames) {
                        self.position = 0;
                    }
                }
                ui.checkbox(&mut self.looping, t!("preview.loop"));
                if let Some(clip) = self.clip {
                    let mut frame = self.seek.unwrap_or(self.position);
                    let response = ui.add(egui::Slider::new(&mut frame, 0..=clip.frames - 1).show_value(false));
                    if response.changed() {
                        self.seek = Some(frame);
                        self.decoder = None;
                    }
                    if !response.dragged() && let Some(target) = self.seek.take() {
                        self.position = target;
                        restart = true;
                    }
                    ui.label(format!("{:.1} / {:.1} s", frame as f64 / FPS as f64, clip.frames as f64 / FPS as f64));
                }
            });
        }
        if matches!(preview, Preview::AnimatedComparison { .. }) {
            ui.weak(t!("preview.compare_hint"));
        }
        let width = ui.available_width();
        let height = (width * 9.0 / 16.0).min(ui.ctx().content_rect().height() * 0.48);
        let (canvas, response) = ui.allocate_exact_size(egui::vec2(width, height), egui::Sense::click_and_drag());
        if !canvas.is_positive() || !ui.is_rect_visible(canvas) || ui.ctx().input(|i| i.viewport().minimized == Some(true)) {
            self.decoder = None;
            self.playing = false;
            self.seek = None;
            return;
        }
        let result = self.poll(ui.ctx()).and_then(|()| {
            if self.error.is_none() && self.decoder.is_none() && self.seek.is_none() && (restart || self.clip.is_none() || self.before.is_none() || self.playing) {
                self.start(ui.ctx(), manifest, preview)?;
            }
            Ok(())
        });
        if let Err(error) = result {
            self.error = Some(error);
            self.decoder = None;
            self.playing = false;
            ui.ctx().request_repaint();
        }
        ui.painter().rect_filled(canvas, 0.0, theme::CHROME);
        if let Some(before) = &self.before {
            let pictures = Pictures { pixels: before.size_vec2(), before: before.id(), after: self.after.as_ref().map(TextureHandle::id) };
            view.paint(ui, canvas, response, pictures, zoom);
        } else if self.error.is_none() {
            ui.put(canvas, egui::Spinner::new());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_invalid_durations_and_unuploadable_frames_before_allocation() {
        for duration in ["0", "-1", "N/A", "NaN", "inf", "1e80"] {
            assert!(Clip::parse(&format!("width=4\nheight=4\nduration={duration}"), 2048).is_err());
        }
        for (width, height, limit) in [(0, 1, 2048), (1921, 1, 4096), (1920, 1081, 4096), (1, 1080, 1024)] {
            assert!(Clip::parse(&format!("width={width}\nheight={height}\nduration=1"), limit).is_err());
        }
    }

    #[test]
    fn comparison_ends_on_last_shared_sample_and_rejects_mismatched_shapes() {
        let first = Clip::parse("width=1920\r\nheight=1080\r\nduration=1.010000\r\n", 2048).unwrap();
        let second = Clip { frames: 40, ..first };
        assert_eq!(Clip::parse("width=4\nheight=4\nduration=0.066667", 2048).unwrap().frames, 2);
        assert_eq!(second.paired(first).unwrap().frames, 31);
        assert_eq!(first.paired(second).unwrap().frames, 31);
        assert!(first.paired(Clip { size: [1080, 1920], ..second }).is_err());
    }

    #[test]
    #[ignore = "requires ffmpeg and ffprobe on PATH"]
    fn decodes_different_rates_in_lockstep_through_a_seek() {
        let dir = std::env::temp_dir().join(format!("ro video {}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let red = dir.join("red.mp4");
        let blue = dir.join("blue.mp4");
        for (file, source) in [(&red, "color=c=red:s=16x16:r=10:d=0.4"), (&blue, "color=c=blue:s=16x16:r=25:d=0.2")] {
            assert!(Command::new("ffmpeg").args(["-v", "error", "-f", "lavfi", "-i", source, "-c:v", "mpeg4"])
                .arg(file).status().unwrap().success());
        }
        let request = Request { source: red, after: Some(blue), poster: None, clip: None, start: 2, playing: true, max_side: 2048 };
        let frames = std::cell::Cell::new(0);
        let result = request.decode(&Control::default(), &|event| {
            match event {
                Event::Info(clip) => assert_eq!(clip.frames, 6),
                Event::Frame(frame) => {
                    assert!(frame.before.pixels[0].r() > 240);
                    assert!(frame.after.unwrap().pixels[0].b() > 240);
                    frames.set(frames.get() + 1);
                }
                Event::Error(error) => panic!("{error}"),
            }
            Ok(())
        });
        std::fs::remove_dir_all(dir).unwrap();
        result.unwrap();
        assert_eq!(frames.get(), 4);
    }

    #[test]
    fn never_presents_a_partial_comparison_or_mixes_adjacent_frames() {
        let pixels = [255, 0, 0, 0, 0, 255, 0, 255, 0];
        let mut stream = &pixels[..];
        let mut scratch = [0; 3];
        let frame = read_frame(&mut stream, [1, 1], &mut scratch, true).unwrap();
        assert_eq!(frame.before.pixels[0], egui::Color32::RED);
        assert_eq!(frame.after.unwrap().pixels[0], egui::Color32::BLUE);
        assert!(read_frame(&mut stream, [1, 1], &mut scratch, true).is_err());
    }
}
