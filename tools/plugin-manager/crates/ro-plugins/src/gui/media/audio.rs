//! One output stream per audition. Dropping the stream stops playback and releases the device and file.

use std::fs::File;
use std::io::{Read, Seek};
use std::time::Duration;

use eframe::egui;
use ro_plugins_core::manifest::Manifest;
use rodio::{Decoder, OutputStream, OutputStreamBuilder, Sink, Source};

use super::super::sound;
use super::theme;

#[derive(Default)]
pub(super) struct Audio {
    playing: Option<Playback>,
    error: Option<String>,
}

struct Playback {
    modified: bool,
    sink: Sink,
    _stream: OutputStream,
}

fn decode<R: Read + Seek + Send + Sync + 'static>(reader: R) -> Result<Decoder<R>, rodio::decoder::DecoderError> {
    let source = Decoder::new_wav(reader)?;
    // A valid WAV header can describe an empty data chunk. Do not open the device for it.
    if source.current_span_len() == Some(0) || source.sample_rate() == 0 || source.channels() == 0 {
        return Err(rodio::decoder::DecoderError::NoStreams);
    }
    Ok(source)
}

impl Playback {
    fn start(manifest: &Manifest, file: &str, modified: bool) -> Result<Self, String> {
        let input = File::open(manifest.preview_path(file)?).map_err(|error| error.to_string())?;
        let source = decode(input).map_err(|error| error.to_string())?;
        let mut stream = OutputStreamBuilder::open_default_stream().map_err(|error| error.to_string())?;
        stream.log_on_drop(false);
        let sink = Sink::connect_new(stream.mixer());
        sink.append(source);
        Ok(Self { modified, sink, _stream: stream })
    }
}

impl Audio {
    pub(super) fn show(&mut self, ui: &mut egui::Ui, manifest: &Manifest, before: &str, after: &str) {
        if self.playing.as_ref().is_some_and(|playing| playing.sink.empty()) {
            self.playing = None;
        }
        ui.horizontal_wrapped(|ui| {
            sound::control(ui);
            for (modified, file, label) in [(false, before, t!("preview.play_original")), (true, after, t!("preview.play_modified"))] {
                let active = self.playing.as_ref().is_some_and(|playing| playing.modified == modified);
                if ui.add(egui::Button::new(label).selected(active)).clicked() {
                    *self = Self::default();
                    match Playback::start(manifest, file, modified) {
                        Ok(playing) => self.playing = Some(playing),
                        Err(error) => self.error = Some(format!("{file}: {error}")),
                    }
                    ui.ctx().request_repaint();
                }
            }
            if ui.add_enabled(self.playing.is_some(), egui::Button::new(t!("preview.stop"))).clicked() {
                self.playing = None;
                ui.ctx().request_repaint();
            }
        });
        if let Some(playing) = &self.playing {
            playing.sink.set_volume(f32::from(sound::volume()) / 100.0);
            ui.ctx().request_repaint_after(Duration::from_millis(100));
        }
        if let Some(error) = &self.error {
            ui.colored_label(theme::RED, error);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    #[test]
    fn rejects_empty_or_corrupt_audio_without_opening_a_device() {
        let empty = b"RIFF\x24\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0\x40\x1f\0\0\x80\x3e\0\0\x02\0\x10\0data\0\0\0\0";
        assert!(decode(Cursor::new(empty)).is_err());
        assert!(decode(Cursor::new(b"not a WAV")).is_err());
    }

    #[test]
    fn short_mono_clip_preserves_first_and_last_samples() {
        let clip = b"RIFF\x28\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0\x40\x1f\0\0\x80\x3e\0\0\x02\0\x10\0data\x04\0\0\0\0\x40\0\xc0";
        let source = decode(Cursor::new(clip)).unwrap();
        assert_eq!(source.sample_rate(), 8000);
        assert_eq!(source.channels(), 1);
        assert!(source.eq([0.5, -0.5]));
    }
}
