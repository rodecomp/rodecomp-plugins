//! `<Name>.toml` plugin files (the build output `build/plugins/<Name>.toml`, installed as `plugins\<Name>.toml` next to
//! the DLL and read by Host.cpp): manifest, setting declarations and the user's values. Also `disabled.txt`.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, SystemTime};

use toml_edit::{DocumentMut, Item};

use crate::semver::{Range, Version};
use crate::settings::{self, Setting, strings};

#[derive(Debug, Clone)]
pub struct Dependency {
    pub name: String,
    /// The range as written in the manifest.
    pub text: String,
    pub range: Range,
}

#[derive(Debug, Clone)]
pub struct Manifest {
    pub path: PathBuf,
    pub name: String,
    pub category: String,
    pub version: Version,
    pub description: String,
    pub depends: Vec<Dependency>,
    /// Plugins that must not run with this one; either side listing the other is enough.
    pub conflicts: Vec<String>,
    /// `[settings.*]` in file order.
    pub settings: Vec<Setting>,
    /// `[[preview]]` in display order; the first is the default.
    pub previews: Vec<Preview>,
    /// `unload = "live"`: the host can unload and reload it in a running game (preview workers switch in place).
    pub live: bool,
}

#[derive(Debug, Clone, PartialEq)]
pub enum Preview {
    Image { source: String },
    Comparison { before: String, after: String },
    Gallery { images: Vec<String> },
    Variants { setting: String, variants: BTreeMap<String, String> },
    Video { source: String, poster: Option<String> },
    AnimatedComparison { before: String, after: String },
    Audio { before: String, after: String },
    Benchmark { source: String },
    /// `example`: values the scene runs with while every setting has its default, for a plugin that does nothing then.
    /// `compare`: whether a second client shows the scene without the plugin, for a plugin with a visible before and after.
    Live { scene: String, example: Vec<(String, settings::Value)>, compare: bool },
    Runtime,
}

fn identifier(text: &str) -> bool {
    !text.is_empty() && text.bytes().all(|c| c.is_ascii_alphanumeric() || matches!(c, b'_' | b'-'))
}

// Windows also treats device names with a media extension (e.g. NUL.png) as devices.
fn device_name(stem: &str) -> bool {
    ["NUL", "CON", "AUX", "PRN"].iter().any(|name| stem.eq_ignore_ascii_case(name))
        || (stem.len() == 4 && matches!(stem.as_bytes()[3], b'1'..=b'9')
            && (stem[..3].eq_ignore_ascii_case("COM") || stem[..3].eq_ignore_ascii_case("LPT")))
}

fn asset(path: &str, extensions: &[&str]) -> Result<(), String> {
    let parts = path.strip_prefix("preview/").and_then(|file| file.split_once('.'));
    if let Some((stem, ext)) = parts {
        if identifier(stem) && !device_name(stem) && extensions.contains(&ext) {
            return Ok(());
        }
    }
    Err(format!("expected preview/<filename>.{}, got {path:?}", extensions.join(" or .")))
}

/// Check each component below the manifest's directory, including Windows junctions, before using it.
pub(crate) fn preview_metadata(path: &Path) -> io::Result<fs::Metadata> {
    let meta = fs::symlink_metadata(path)?;
    #[cfg(windows)]
    let linked = {
        use std::os::windows::fs::MetadataExt;
        meta.file_attributes() & 0x400 != 0 // FILE_ATTRIBUTE_REPARSE_POINT
    };
    #[cfg(not(windows))]
    let linked = meta.is_symlink();
    if linked {
        return Err(io::Error::other("preview path must not be a link"));
    }
    Ok(meta)
}

impl Preview {
    fn parse(table: &toml_edit::Table, settings: &[Setting]) -> Result<Self, String> {
        const IMAGE: &[&str] = &["png", "webp"];
        let string = |key: &str| {
            table.get(key).and_then(Item::as_str).filter(|s| !s.is_empty()).ok_or_else(|| format!("{key}: expected a non-empty string"))
        };
        let file = |key: &str, extensions: &[&str]| {
            let path = string(key)?;
            asset(path, extensions).map_err(|why| format!("{key}: {why}"))?;
            Ok::<_, String>(path.to_owned())
        };
        let keys = |allowed: &[&str]| {
            for (key, _) in table.iter() {
                if key != "type" && !allowed.contains(&key) {
                    return Err(format!("unknown key {key}"));
                }
            }
            Ok(())
        };
        match string("type")? {
            "image" => {
                keys(&["source"])?;
                Ok(Self::Image { source: file("source", IMAGE)? })
            }
            "comparison" => {
                keys(&["before", "after"])?;
                Ok(Self::Comparison { before: file("before", IMAGE)?, after: file("after", IMAGE)? })
            }
            "gallery" => {
                keys(&["images"])?;
                let images = strings(table.get("images").ok_or("needs images")?)?;
                if images.is_empty() {
                    return Err("images must not be empty".into());
                }
                for path in &images {
                    asset(path, IMAGE)?;
                }
                Ok(Self::Gallery { images })
            }
            "variants" => {
                keys(&["setting", "variants"])?;
                let setting = string("setting")?;
                let Some(settings::Kind::Enum(choices)) = settings.iter().find(|s| s.key == setting).map(|s| &s.kind) else {
                    return Err(format!("{setting} is not an enum setting"));
                };
                let entries = table.get("variants").and_then(Item::as_table_like).ok_or("variants: expected a table")?;
                let mut variants = BTreeMap::new();
                for (value, item) in entries.iter() {
                    if !choices.iter().any(|choice| choice.value == value) {
                        return Err(format!("{value:?} is not a value of {setting}"));
                    }
                    let path = item.as_str().ok_or_else(|| format!("variants.{value}: expected a string"))?;
                    asset(path, IMAGE)?;
                    variants.insert(value.to_owned(), path.to_owned());
                }
                if variants.is_empty() {
                    return Err("variants must not be empty".into());
                }
                Ok(Self::Variants { setting: setting.to_owned(), variants })
            }
            "video" => {
                keys(&["source", "poster"])?;
                let poster = table.contains_key("poster").then(|| file("poster", IMAGE)).transpose()?;
                Ok(Self::Video { source: file("source", &["mp4"])?, poster })
            }
            "animated-comparison" => {
                keys(&["before", "after"])?;
                Ok(Self::AnimatedComparison { before: file("before", &["mp4"])?, after: file("after", &["mp4"])? })
            }
            "audio" => {
                keys(&["before", "after"])?;
                Ok(Self::Audio { before: file("before", &["wav"])?, after: file("after", &["wav"])? })
            }
            "benchmark" => {
                keys(&["source"])?;
                Ok(Self::Benchmark { source: file("source", &["json"])? })
            }
            "runtime" => {
                keys(&[])?;
                Ok(Self::Runtime)
            }
            "live" => {
                keys(&["scene", "example", "compare"])?;
                let scene = string("scene")?;
                if scene.len() > 80 || !identifier(scene) {
                    return Err(format!("invalid scene {scene:?}"));
                }
                let mut example = Vec::new();
                if let Some(item) = table.get("example") {
                    for (key, value) in item.as_table_like().ok_or("example: expected a table")?.iter() {
                        let setting = settings.iter().find(|s| s.key == key).ok_or_else(|| format!("example: no setting {key}"))?;
                        example.push((key.to_owned(), setting.kind.check(value).map_err(|why| format!("example.{key}: {why}"))?));
                    }
                }
                let compare = match table.get("compare") {
                    None => true,
                    Some(item) => item.as_bool().ok_or("compare: expected true or false")?,
                };
                Ok(Self::Live { scene: scene.to_owned(), example, compare })
            }
            other => Err(format!("unknown type {other:?}")),
        }
    }
}

/// Valid manifests by name (ordinal order, like Host.cpp's std::map).
pub type Manifests = BTreeMap<String, Manifest>;

pub const EXTENSION: &str = "toml";

fn file_name(path: &Path) -> String {
    path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()
}

/// Host.cpp ParseVersion: like semver but at most 9 digits per core number.
fn host_version_ok(text: &str) -> bool {
    Version::parse(text).is_ok() && text.split('-').next().unwrap_or("").split('.').all(|part| part.len() <= 9)
}

/// Host.cpp ParseRange accepts only the normalised form: `op` + full version tokens, sets joined by `||`, none empty.
fn host_range_ok(text: &str) -> bool {
    let mut set_len = 0;
    for token in text.split_whitespace() {
        if token == "||" {
            if set_len == 0 {
                return false;
            }
            set_len = 0;
            continue;
        }
        let version = [">=", "<=", ">", "<", "="].iter().find_map(|op| token.strip_prefix(op));
        match version {
            Some(version) if host_version_ok(version) => set_len += 1,
            _ => return false,
        }
    }
    set_len > 0
}

/// `exe` is the `[exe]` table older builds wrote (relsigs checked at runtime); still accepted, ignored.
const TOP_LEVEL: &[&str] = &["name", "category", "version", "description", "conflicts", "libs", "dependencies", "settings", "exe", "preview", "unload"];

impl Manifest {
    /// Reads and validates a plugin file; `<file>: <why>` when the host would refuse it.
    pub fn read(path: &Path) -> Result<Manifest, String> {
        let file = file_name(path);
        let text = fs::read_to_string(path).map_err(|error| format!("{file}: {error}"))?;
        Manifest::parse(path, &text).map_err(|why| format!("{file}: {why}"))
    }

    /// Validates `text` as the plugin file at `path` (its stem must be the name).
    pub fn parse(path: &Path, text: &str) -> Result<Manifest, String> {
        let document: DocumentMut = text.parse().map_err(|error: toml_edit::TomlError| {
            let line = error.span().map(|span| text[..span.start].matches('\n').count() + 1);
            match line {
                Some(line) => format!("line {line}: {}", error.message().trim_end()),
                None => error.message().trim_end().to_owned(),
            }
        })?;
        let root = document.as_table();
        for (key, _) in root.iter() {
            if !TOP_LEVEL.contains(&key) {
                return Err(format!("unknown key {key}"));
            }
        }
        let required = |key: &str| -> Result<String, String> {
            let item = root.get(key).ok_or_else(|| format!("needs {key}"))?;
            match item.as_str() {
                Some(text) if !text.is_empty() => Ok(text.to_owned()),
                _ => Err(format!("{key}: expected a non-empty string")),
            }
        };
        let name = required("name")?;
        let category = required("category")?;
        let version_text = required("version")?;
        let version = Version::parse(&version_text).map_err(|error| format!("version: {error}"))?;
        if !host_version_ok(&version_text) {
            return Err(format!("version: invalid version '{version_text}'"));
        }
        let stem = path.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
        if !name.eq_ignore_ascii_case(&stem) {
            return Err(format!("names plugin {name}; the file must be {name}.toml"));
        }
        let description = match root.get("description") {
            None => String::new(),
            Some(item) => item.as_str().ok_or("description: expected a string")?.to_owned(),
        };
        let list = |key: &str| root.get(key).map(strings).transpose().map_err(|why| format!("{key}: {why}"));
        let conflicts = list("conflicts")?.unwrap_or_default();
        list("libs")?;
        let mut depends = Vec::new();
        if let Some(item) = root.get("dependencies") {
            let table = item.as_table_like().ok_or("dependencies: expected a table")?;
            for (dependency, range) in table.iter() {
                let text = range.as_str().ok_or_else(|| format!("dependencies.{dependency}: expected a string"))?;
                let parsed = Range::parse(text).map_err(|error| format!("dependencies.{dependency}: {error}"))?;
                if !host_range_ok(text) {
                    return Err(format!("dependencies.{dependency}: invalid range \"{text}\""));
                }
                depends.push(Dependency { name: dependency.to_owned(), text: text.to_owned(), range: parsed });
            }
        }
        let mut settings = Vec::new();
        if let Some(item) = root.get("settings") {
            let table = item.as_table_like().ok_or("settings: expected a table")?;
            for (key, item) in table.iter() {
                let declaration = item.as_table_like().ok_or_else(|| format!("settings.{key}: expected a table"))?;
                settings.push(Setting::parse(key, declaration).map_err(|why| format!("settings.{key}: {why}"))?);
            }
        }
        settings::check_conditions(&settings)?;
        let mut previews = Vec::new();
        if let Some(item) = root.get("preview") {
            let tables = item.as_array_of_tables().ok_or("preview: expected [[preview]] tables")?;
            if name.ends_with(['.', ' ']) || name.contains(['/', '\\', ':']) || device_name(name.split('.').next().unwrap()) {
                return Err(format!("preview: invalid plugin directory {name:?}"));
            }
            for (i, table) in tables.iter().enumerate() {
                previews.push(Preview::parse(table, &settings).map_err(|why| format!("preview[{}]: {why}", i + 1))?);
            }
        }
        let live = match root.get("unload").map(|item| item.as_str()) {
            None => false,
            Some(Some("live")) => true,
            Some(Some("restart")) => false,
            Some(_) => return Err("unload: expected \"live\" or \"restart\"".into()),
        };
        Ok(Manifest { path: path.to_owned(), name, category, version, description, depends, conflicts, settings, previews, live })
    }

    fn visit_assets<'a>(&'a self, mut visit: impl FnMut(&'a str)) {
        for preview in &self.previews {
            match preview {
                Preview::Image { source } | Preview::Benchmark { source } => visit(source),
                Preview::Comparison { before, after } | Preview::AnimatedComparison { before, after } | Preview::Audio { before, after } => {
                    visit(before);
                    visit(after);
                }
                Preview::Video { source, poster } => {
                    visit(source);
                    if let Some(path) = poster {
                        visit(path);
                    }
                }
                Preview::Gallery { images } => images.iter().for_each(|path| visit(path)),
                Preview::Variants { variants, .. } => variants.values().for_each(|path| visit(path)),
                Preview::Live { .. } | Preview::Runtime => {}
            }
        }
    }

    pub(crate) fn preview_assets(&self) -> BTreeSet<&str> {
        let mut assets = BTreeSet::new();
        self.visit_assets(|path| { assets.insert(path); });
        assets
    }

    /// Resolve a declared asset on demand. A missing preview does not invalidate installed settings or prevent uninstall.
    pub fn preview_path(&self, path: &str) -> Result<PathBuf, String> {
        let mut found = false;
        self.visit_assets(|declared| found |= declared == path);
        if !found {
            return Err(format!("{}: undeclared preview {path:?}", self.name));
        }
        self.asset_path(path)
    }

    pub(crate) fn asset_path(&self, path: &str) -> Result<PathBuf, String> {
        let mut file = self.path.with_file_name(&self.name);
        let check = |file: &Path| preview_metadata(file).map_err(|why| format!("{}: {why}", file.display()));
        check(&file)?;
        file.push("preview");
        check(&file)?;
        file.push(path.strip_prefix("preview/").expect("validated preview path"));
        let meta = check(&file)?;
        if !meta.is_file() {
            return Err(format!("{}: expected a preview file", file.display()));
        }
        if path.ends_with(".mp4") && meta.len() >= 5_000_000 {
            return Err(format!("{}: video must be smaller than 5000000 bytes", file.display()));
        }
        Ok(file)
    }

    pub fn text(&self) -> String {
        fs::read(&self.path).map(|bytes| String::from_utf8_lossy(&bytes).into_owned()).unwrap_or_default()
    }

    pub fn setting(&self, key: &str) -> Option<&Setting> {
        self.settings.iter().find(|setting| setting.key.eq_ignore_ascii_case(key))
    }

    /// Writes (`Some`, validated against the declaration) or removes (`None`) the `value` of setting `key` in the
    /// file, keeping everything else of it. Returns the canonical key.
    pub fn write_value(&self, key: &str, value: Option<&Item>) -> Result<String, String> {
        let setting = self.setting(key).ok_or_else(|| {
            let keys: Vec<&str> = self.settings.iter().map(|s| s.key.as_str()).collect();
            let keys = if keys.is_empty() { "none".to_owned() } else { keys.join(", ") };
            format!("{}: no setting {key} (settings: {keys})", self.name)
        })?;
        let checked = value
            .map(|item| setting.kind.check(item).map_err(|why| format!("{} {}: {why}", self.name, setting.key)))
            .transpose()?;
        let text = fs::read_to_string(&self.path).map_err(|error| format!("{}: {error}", self.path.display()))?;
        let mut document: DocumentMut = text.parse().map_err(|error: toml_edit::TomlError| error.message().to_owned())?;
        settings::edit_value(&mut document, &setting.key, checked.as_ref().map(settings::Value::to_toml))?;
        settings::write_atomically(&self.path, &document.to_string())
            .map_err(|error| format!("writing {}: {error}", self.path.display()))?;
        Ok(setting.key.clone())
    }
}

/// Files in `directory` with the extension `extension` (case-insensitive), sorted by name.
pub fn files_with_extension(directory: &Path, extension: &str) -> Vec<PathBuf> {
    let Ok(entries) = fs::read_dir(directory) else { return Vec::new() };
    let mut files: Vec<PathBuf> = entries
        .filter_map(|entry| entry.ok())
        .filter(|entry| entry.file_type().is_ok_and(|kind| kind.is_file()))
        .map(|entry| entry.path())
        .filter(|path| path.extension().is_some_and(|ext| ext.eq_ignore_ascii_case(extension)))
        .collect();
    files.sort();
    files
}

/// The stem of every file with `extension`, sorted.
pub fn stems(directory: &Path, extension: &str) -> Vec<String> {
    files_with_extension(directory, extension)
        .iter()
        .filter_map(|path| path.file_stem().map(|stem| stem.to_string_lossy().into_owned()))
        .collect()
}

/// A file's size, modification and creation time.
type Stamp = (u64, SystemTime, Option<SystemTime>);

/// [`Manifest::read`], parsed again only when the file changed: parsing every plugin's file takes 50 to 100 ms, and one
/// switch in the window reads them several times.
fn read_cached(path: &Path) -> Result<Manifest, String> {
    static PARSED: LazyLock<Mutex<HashMap<PathBuf, (Stamp, Result<Manifest, String>)>>> = LazyLock::new(Default::default);
    // Taken before reading: a write in between makes the next call read again.
    let stamp = fs::metadata(path).ok().and_then(|meta| Some((meta.len(), meta.modified().ok()?, meta.created().ok())));
    // A file changed just now can change again within the clock's resolution.
    let settled = stamp.filter(|(_, modified, _)| modified.elapsed().is_ok_and(|age| age > Duration::from_secs(1)));
    let mut parsed = PARSED.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
    if let Some(stamp) = settled && let Some((known, manifest)) = parsed.get(path) && *known == stamp {
        return manifest.clone();
    }
    let manifest = Manifest::read(path);
    match settled {
        Some(stamp) => { parsed.insert(path.to_owned(), (stamp, manifest.clone())); }
        None => { parsed.remove(path); }
    }
    manifest
}

/// Every valid `*.toml` of `directory` by name, and the error of each invalid one.
pub fn manifests(directory: &Path) -> (Manifests, Vec<String>) {
    let mut found = Manifests::new();
    let mut errors = Vec::new();
    for path in files_with_extension(directory, EXTENSION) {
        match read_cached(&path) {
            Ok(manifest) => {
                found.insert(manifest.name.clone(), manifest);
            }
            Err(error) => errors.push(error),
        }
    }
    (found, errors)
}

/// The name in `found` equal to `name` ignoring case.
pub fn canonical<'a>(found: &'a Manifests, name: &str) -> Option<&'a str> {
    found.keys().find(|candidate| candidate.eq_ignore_ascii_case(name)).map(String::as_str)
}

pub const DISABLED_FILE: &str = "disabled.txt";

/// plugins/disabled.txt: one name per line, `#` starts a comment.
pub fn read_disabled(plugins: &Path) -> Vec<String> {
    let Ok(bytes) = fs::read(plugins.join(DISABLED_FILE)) else { return Vec::new() };
    String::from_utf8_lossy(&bytes)
        .lines()
        .filter_map(|line| line.split('#').next().and_then(|text| text.split_whitespace().next()).map(str::to_owned))
        .collect()
}

pub fn is_disabled(disabled: &[String], name: &str) -> bool {
    disabled.iter().any(|entry| entry.eq_ignore_ascii_case(name))
}

/// Rewrites disabled.txt with `names` (sorted case-insensitively, deduplicated), keeping its comment lines, atomically.
pub fn write_disabled(plugins: &Path, names: &[String]) -> io::Result<()> {
    let path = plugins.join(DISABLED_FILE);
    let mut lines: Vec<String> = match fs::read(&path) {
        Ok(bytes) => String::from_utf8_lossy(&bytes)
            .lines()
            .filter(|line| line.trim_start().starts_with('#'))
            .map(str::to_owned)
            .collect(),
        Err(_) => vec!["# Plugins turned off: one name per line. Edited by ro-plugins.".to_owned()],
    };
    let mut sorted: Vec<String> = names.to_vec();
    sorted.sort();
    sorted.dedup();
    sorted.sort_by_key(|name| name.to_lowercase());
    lines.extend(sorted);
    let temporary = path.with_extension("tmp");
    fs::write(&temporary, lines.join("\n") + "\n")?;
    fs::rename(&temporary, &path)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::settings::Value;
    use crate::testutil::TempDir;

    #[test]
    fn a_changed_file_is_parsed_again() {
        let dir = TempDir::new();
        let path = dir.path().join("A.toml");
        let write = |version: &str, age: u64| {
            dir.write("A.toml", &format!("name = \"A\"\ncategory = \"C\"\nversion = \"{version}\"\n"));
            fs::File::options().write(true).open(&path).unwrap().set_modified(SystemTime::now() - Duration::from_secs(age)).unwrap();
        };
        let version = || manifests(dir.path()).0["A"].version.to_string();
        write("1.0.0", 60);
        assert_eq!((version(), version()), ("1.0.0".into(), "1.0.0".into()));
        // The same size, another time; then twice within a moment.
        write("1.0.1", 30);
        assert_eq!(version(), "1.0.1");
        write("1.0.2", 0);
        assert_eq!(version(), "1.0.2");
        write("1.0.3", 0);
        assert_eq!(version(), "1.0.3");
        dir.write("A.toml", "broken");
        assert_eq!(manifests(dir.path()).1.len(), 1);
    }

    #[test]
    fn reads_valid_manifest() {
        let dir = TempDir::new();
        dir.write(
            "A.toml",
            "name = \"A\"\ncategory = \"C\"\nversion = \"1.2.3\"\ndescription = \"d\"\nconflicts = [\"X\"]\nlibs = [\"user32.lib\"]\n\n\
             [dependencies]\nB = \">=1.0.0 <2.0.0-0\"\n\n[settings.Title]\ntype = \"string\"\ndefault = \"t\"\n",
        );
        let manifest = Manifest::read(&dir.path().join("A.toml")).unwrap();
        assert_eq!(manifest.name, "A");
        assert_eq!(manifest.category, "C");
        assert_eq!(manifest.description, "d");
        assert_eq!(manifest.version.to_string(), "1.2.3");
        assert_eq!(manifest.conflicts, ["X"]);
        assert_eq!(manifest.depends[0].name, "B");
        assert_eq!(manifest.depends[0].text, ">=1.0.0 <2.0.0-0");
        assert_eq!(manifest.settings[0].current(), &Value::Str("t".into()));
    }

    const PREVIEW_PLUGIN: &str = "name='A'\ncategory='C'\nversion='1.0.0'\n";

    #[test]
    fn previews_keep_order_and_share_declared_media() {
        let text = r#"
[[preview]]
type='comparison'
before='preview/off.png'
after='preview/on.webp'
[[preview]]
type='variants'
setting='Style'
[preview.variants]
Default='preview/on.webp'
[[preview]]
type='image'
source='preview/still.png'
[[preview]]
type='gallery'
images=['preview/on.webp','preview/other.png']
[[preview]]
type='video'
source='preview/demo.mp4'
poster='preview/poster.png'
[[preview]]
type='animated-comparison'
before='preview/start.mp4'
after='preview/end.mp4'
[[preview]]
type='audio'
before='preview/original.wav'
after='preview/effect.wav'
[[preview]]
type='benchmark'
source='preview/stats.json'
[[preview]]
type='live'
scene='water_1-test'
example={ Style='Default' }
compare=false
[[preview]]
type='runtime'
[settings.Style]
type='enum'
values=['Default','Classic']
default='Classic'
"#;
        let manifest = Manifest::parse(Path::new("A.toml"), &format!("{PREVIEW_PLUGIN}{text}")).unwrap();
        assert!(matches!(&manifest.previews[0], Preview::Comparison { before, after } if before == "preview/off.png" && after == "preview/on.webp"));
        assert!(matches!(&manifest.previews[1], Preview::Variants { setting, variants } if setting == "Style" && variants["Default"] == "preview/on.webp"));
        assert!(matches!(&manifest.previews[8], Preview::Live { scene, example, compare: false } if scene == "water_1-test"
            && *example == [("Style".to_owned(), settings::Value::Str("Default".to_owned()))]));
        assert!(matches!(manifest.previews[9], Preview::Runtime));
        assert_eq!(manifest.preview_assets(), BTreeSet::from([
            "preview/off.png", "preview/on.webp", "preview/still.png", "preview/other.png", "preview/demo.mp4",
            "preview/poster.png", "preview/start.mp4", "preview/end.mp4", "preview/original.wav", "preview/effect.wav", "preview/stats.json",
        ]));
    }

    #[test]
    fn previews_reject_bad_fields_paths_and_references() {
        let settings = "[settings.Style]\ntype='enum'\nvalues=['One']\ndefault='One'\n[settings.N]\ntype='int'\ndefault=1\n";
        for entry in [
            "type='unknown'", "type='image'", "type='image'\nsource='preview/a.png'\nposter='preview/a.png'",
            "type='runtime'\nsource='../game.log'",
            "type='live'\nscene='a'\nexample={ Missing=1 }", "type='live'\nscene='a'\nexample={ N='text' }", "type='live'\nscene='a'\nexample=1", "type='live'\nscene='a'\ncompare='no'",
            "type='image'\nsource='preview/../a.png'", "type='image'\nsource='preview/a/b.png'",
            "type='image'\nsource='preview/a\\b.png'", "type='image'\nsource='preview/a.b.png'",
            "type='image'\nsource='C:/a.png'", "type='image'\nsource='preview/a.mp4'",
            "type='image'\nsource='preview/nUl.png'", "type='video'\nsource='preview/COM1.mp4'",
            "type='gallery'\nimages=[]", "type='gallery'\nimages=['preview/a.png',1]",
            "type='video'\nsource='preview/a.mp4'\nposter='preview/a.mp4'", "type='audio'\nbefore='preview/a.wav'",
            "type='live'\nscene='water/01'", "type='live'\nscene=''", "type='live'\nscene='é'",
            "type='variants'\nsetting='Style'\nvariants={}", "type='variants'\nsetting='Style'\nvariants={Two='preview/a.png'}",
            "type='variants'\nsetting='N'\nvariants={One='preview/a.png'}", "type='variants'\nsetting='Missing'\nvariants={One='preview/a.png'}",
        ] {
            let text = format!("{PREVIEW_PLUGIN}{settings}[[preview]]\n{entry}\n");
            let why = Manifest::parse(Path::new("A.toml"), &text).unwrap_err();
            assert!(why.starts_with("preview[1]:"), "{entry}: {why}");
        }
        for len in [80, 81] {
            let text = format!("{PREVIEW_PLUGIN}[[preview]]\ntype='live'\nscene='{}'", "x".repeat(len));
            assert_eq!(Manifest::parse(Path::new("A.toml"), &text).is_ok(), len == 80);
        }
    }

    #[test]
    fn ignores_the_legacy_exe_table() {
        let dir = TempDir::new();
        let text = "name = \"A\"\ncategory = \"C\"\nversion = \"1.0.0\"\n\n[exe]\nrelsig-id = \"v1-x\"\n\"?F@@YAXXZ\" = \"0011\"\n";
        dir.write("A.toml", text);
        assert_eq!(Manifest::read(&dir.path().join("A.toml")).unwrap().name, "A");
    }

    #[test]
    fn rejects_bad_manifests() {
        let dir = TempDir::new();
        let head = "name = \"A\"\ncategory = \"C\"\nversion = \"1.0.0\"\n";
        let cases = [
            ("name = \"A\"\n".to_owned(), "A.toml: needs category"),
            ("category = \"C\"\nversion = \"1.0.0\"\n".to_owned(), "A.toml: needs name"),
            ("name = \"B\"\ncategory = \"C\"\nversion = \"1.0.0\"\n".to_owned(), "A.toml: names plugin B; the file must be B.toml"),
            ("name = \"A\"\ncategory = \"C\"\nversion = \"1.0\"\n".to_owned(), "A.toml: version: invalid version '1.0' (expected MAJOR.MINOR.PATCH[-prerelease])"),
            ("name = \"A\"\ncategory = \"C\"\nversion = 1\n".to_owned(), "A.toml: version: expected a non-empty string"),
            (format!("{head}foo = 1\n"), "A.toml: unknown key foo"),
            (format!("{head}description = 1\n"), "A.toml: description: expected a string"),
            (format!("{head}conflicts = \"B\"\n"), "A.toml: conflicts: expected an array of strings, got a string"),
            (format!("{head}[dependencies]\nB = \"^1.0.0\"\n"), "A.toml: dependencies.B: invalid range \"^1.0.0\""),
            (format!("{head}[dependencies]\nB = 1\n"), "A.toml: dependencies.B: expected a string"),
            (format!("{head}[dependencies]\nB = \">*\"\n"), "A.toml: dependencies.B: '>*' matches nothing"),
            (format!("{head}[settings.K]\ntype = \"int\"\n"), "A.toml: settings.K: needs a default"),
            ("name = \"A\"\nname = \"B\"\n".to_owned(), "A.toml: line 2: duplicate key"),
        ];
        for (text, error) in cases {
            dir.write("A.toml", &text);
            assert_eq!(Manifest::read(&dir.path().join("A.toml")).unwrap_err(), error, "{text}");
        }
    }

    #[test]
    fn writes_and_resets_a_value() {
        let dir = TempDir::new();
        let text = "# mine\nname = \"A\"\ncategory = \"C\"\nversion = \"1.0.0\"\n\n[settings.N] # count\ntype = \"int\"\nmax = 9\ndefault = 1\n";
        dir.write("A.toml", text);
        let path = dir.path().join("A.toml");
        let manifest = Manifest::read(&path).unwrap();
        assert_eq!(manifest.write_value("n", Some(&toml_edit::value(4))).unwrap(), "N");
        assert_eq!(fs::read_to_string(&path).unwrap(), format!("{text}value = 4\n"));
        assert_eq!(Manifest::read(&path).unwrap().settings[0].current(), &Value::Int(4));
        assert_eq!(manifest.write_value("N", Some(&toml_edit::value(10))).unwrap_err(), "A N: 10 is above the maximum 9");
        assert_eq!(manifest.write_value("Z", None).unwrap_err(), "A: no setting Z (settings: N)");
        manifest.write_value("N", None).unwrap();
        assert_eq!(fs::read_to_string(&path).unwrap(), text);
    }

    #[test]
    fn disabled_round_trip() {
        let dir = TempDir::new();
        assert!(read_disabled(dir.path()).is_empty());
        dir.write("disabled.txt", "# keep me\nB  # trailing\n\n  a\n#C\n");
        assert_eq!(read_disabled(dir.path()), ["B", "a"]);
        write_disabled(dir.path(), &["b".into(), "A".into(), "b".into()]).unwrap();
        assert_eq!(fs::read_to_string(dir.path().join("disabled.txt")).unwrap(), "# keep me\n#C\nA\nb\n");
    }
}
