//! What the window shows, read from disk, plus the background watchers: a `notify` watcher on the client's
//! plugins/ directory and a ~1 s process poll. Both wake the UI only when something changed.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::Duration;

use eframe::egui;
use notify::{RecommendedWatcher, RecursiveMode, Watcher};
use ro_plugins_core::manifest::{self, Manifest, Manifests};
use ro_plugins_core::ops::{Change, Client};
use ro_plugins_core::resolve::{self, Prediction, State};
use ro_plugins_core::semver::{Comparator, Op, Range, Version};
use ro_plugins_core::status::{self, Freshness, GameProcess, PendingChange, Processes, Status};

/// How a status reads at a glance.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Tone {
    Good,
    Off,
    Warn,
    Bad,
    Info,
}

/// The one status the window shows for a plugin: the installed files and the last game run, merged.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Health {
    pub tone: Tone,
    /// The status's key in the language files (`status.active`…); shown with `i18n::text`.
    pub label: &'static str,
    /// One sentence, only when something is wrong or pending.
    pub detail: Option<String>,
}

impl Health {
    fn new(tone: Tone, label: &'static str, detail: Option<String>) -> Health {
        Health { tone, label, detail }
    }

    pub fn needs_attention(&self) -> bool {
        matches!(self.tone, Tone::Warn | Tone::Bad)
    }
}

/// A dependency range the way a person writes it: `^1.2.0`, `~1.2.0`, `1.2.0`, "any version".
pub fn human_range(range: &Range) -> String {
    fn set(comparators: &[Comparator]) -> String {
        let zero = Version::new(0, 0, 0);
        match comparators {
            [] => t!("range.any").to_owned(),
            [only] if only.op == Op::Ge && only.version == zero => t!("range.any").to_owned(),
            [only] if only.op == Op::Eq => only.version.to_string(),
            [low, high] if low.op == Op::Ge && high.op == Op::Lt && high.version.prerelease == ["0"] => {
                let (a, b) = (&low.version, &high.version);
                let next_major = (a.major + 1, 0, 0);
                let next_minor = (a.major, a.minor + 1, 0);
                let upper = (b.major, b.minor, b.patch);
                if (a.major > 0 && upper == next_major) || (a.major == 0 && a.minor > 0 && upper == next_minor) {
                    format!("^{a}")
                } else if upper == next_minor {
                    format!("~{a}")
                } else {
                    t!("range.between", low = a, high = format!("{}.{}.{}", b.major, b.minor, b.patch))
                }
            }
            several => several.iter().map(|c| format!("{}{}", c.op.as_str(), c.version)).collect::<Vec<_>>().join(" "),
        }
    }
    range.0.iter().map(|comparators| set(comparators)).reduce(|a, b| t!("range.or", a = a, b = b)).unwrap_or_default()
}

/// Why a plugin that is installed and turned on still cannot load.
fn blocked_reason(found: &Manifests, predicted: &BTreeMap<String, Prediction>, name: &str) -> String {
    let reason = predicted.get(name).map_or("", |p| p.reason.as_str());
    if let Some(chain) = reason.strip_prefix("in dependency cycle ") {
        return t!("blocked.cycle", chain = chain.replace(" -> ", " → "));
    }
    for dependency in found.get(name).map(|m| m.depends.as_slice()).unwrap_or_default() {
        let Some(target) = found.get(&dependency.name) else {
            return t!("blocked.missing", name = dependency.name);
        };
        match predicted.get(&dependency.name).map(|p| p.state) {
            Some(State::Off) => return t!("blocked.off", name = dependency.name),
            Some(State::Disabled | State::FailedLoad) => return t!("blocked.cant_load", name = dependency.name),
            _ => {}
        }
        if !dependency.range.satisfied_by(&target.version) {
            return t!("blocked.version", name = dependency.name, range = human_range(&dependency.range), version = target.version);
        }
    }
    reason.to_owned()
}

/// Plugins blocked because `name` won a conflict over them (their reason is "conflicts with <name>").
fn conflict_losers(predicted: &BTreeMap<String, Prediction>, name: &str) -> Vec<String> {
    let reason = format!("conflicts with {name}");
    predicted.iter().filter(|(_, p)| p.state == State::Disabled && p.reason == reason).map(|(n, _)| n.clone()).collect()
}

fn health(found: &Manifests, predicted: &BTreeMap<String, Prediction>, status: &Status, live: bool, name: &str) -> Health {
    let recorded = status.plugins.get(name);
    let losers = conflict_losers(predicted, name);
    if !losers.is_empty() && matches!(predicted[name].state, State::Loaded | State::FailedInit | State::Pending) {
        return Health::new(
            Tone::Warn,
            key!("status.in_conflict"),
            Some(t!("detail.conflict", names = losers.join(", "))),
        );
    }
    match predicted[name].state {
        State::Off => {
            let still = live && recorded.is_some_and(|r| r.state == "loaded");
            Health::new(Tone::Off, key!("status.off"), still.then(|| t!("detail.still_loaded").to_owned()))
        }
        State::Disabled => Health::new(Tone::Warn, key!("status.blocked"), Some(blocked_reason(found, predicted, name))),
        State::FailedLoad => Health::new(Tone::Bad, key!("status.cant_load"), Some(t!("detail.dll_missing", name = name))),
        State::Refused => Health::new(Tone::Bad, key!("status.not_accepted"), Some(t!("detail.no_toml", name = name))),
        State::Loaded | State::FailedInit | State::Pending => {
            // What the last game run did only counts for the version that is still installed.
            let same_version = recorded.is_some_and(|r| found.get(name).is_some_and(|m| m.version.to_string() == r.version));
            match recorded.map(|r| r.state.as_str()).filter(|_| same_version) {
                Some("loaded") => Health::new(Tone::Good, key!("status.active"), None),
                Some("failed-init") => Health::new(Tone::Bad, key!("status.failed_start"), Some(t!("detail.failed_start").to_owned())),
                Some("failed-load") => {
                    let reason = recorded.map_or("", |r| r.reason.as_str());
                    let detail = match reason.strip_prefix("built for a different ") {
                        // The host found an exe function the DLL imports missing from the running exe.
                        Some(_) => t!("detail.other_exe").to_owned(),
                        None if reason.is_empty() => t!("detail.windows_failed").to_owned(),
                        None => t!("detail.load_failed", reason = reason),
                    };
                    Health::new(Tone::Bad, key!("status.failed_load"), Some(detail))
                }
                _ => {
                    let when = if live { t!("detail.restart") } else { t!("detail.next_start") };
                    Health::new(Tone::Info, key!("status.ready"), Some(when.to_owned()))
                }
            }
        }
    }
}

/// The installed plugins of a client and everything derived from them.
pub struct Snapshot {
    pub client: Client,
    pub found: Manifests,
    pub errors: Vec<String>,
    pub status: Status,
    pub predicted: BTreeMap<String, Prediction>,
    pub disabled: Vec<String>,
    pub freshness: Freshness,
    /// Names in display order (case-insensitive), including refused DLLs.
    pub names: Vec<String>,
    /// The status shown for each name.
    pub health: BTreeMap<String, Health>,
    /// The essential plugins and their dependencies (what setup turns on), marked as recommended.
    pub recommended: Vec<String>,
    /// What changed since the running game started; empty when it isn't running.
    pub pending_changes: Vec<PendingChange>,
}

/// A plugin whose last run failed, for the failure banner.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Failure {
    pub name: String,
    /// What the host recorded, short: `built for a different Ragexe.exe`; empty when it said nothing.
    pub reason: String,
    /// The status's key, shown (lowercase) when there is no reason.
    pub label: &'static str,
    /// Rebuilt plugins fix it: the window offers Update.
    pub other_exe: bool,
}

/// The plugins that failed in the last run (for the version still installed), from their shown status.
fn failures(status: &Status, health: &BTreeMap<String, Health>) -> Vec<Failure> {
    health
        .iter()
        .filter(|(_, h)| h.label == key!("status.failed_load") || h.label == key!("status.failed_start"))
        .map(|(name, h)| {
            let record = status.plugins.get(name);
            let other_exe = record.is_some_and(|r| r.built_for_other_exe());
            let reason = match record {
                Some(r) if other_exe => r.reason.split(':').next().unwrap_or_default().trim().to_owned(),
                Some(r) if !r.reason.is_empty() && h.label == key!("status.failed_load") => r.reason.clone(),
                _ => String::new(),
            };
            Failure { name: name.clone(), reason, label: h.label, other_exe }
        })
        .collect()
}

impl Snapshot {
    pub fn read(client: &Path, recorded_image: Option<&Path>) -> Snapshot {
        let client = Client::new(client);
        let (found, errors) = client.manifests();
        let status = client.status();
        let disabled = manifest::read_disabled(&client.plugins);
        let predicted = resolve::predict_from(&found, &manifest::stems(&client.plugins, "dll"), &disabled);
        let freshness = status::freshness_with_image(&client.dir, &client.plugins, &status, recorded_image);
        let mut names: Vec<String> = predicted.keys().cloned().collect();
        names.sort_by_key(|name| name.to_lowercase());
        let live = status.exists && freshness.live;
        let health = names.iter().map(|name| (name.clone(), health(&found, &predicted, &status, live, name))).collect();
        let recommended = ro_plugins_core::setup::recommended(&found);
        let pending_changes = status::pending_changes(&status, &freshness, &disabled);
        Snapshot { client, found, errors, status, predicted, disabled, freshness, names, health, recommended, pending_changes }
    }

    pub fn is_off(&self, name: &str) -> bool {
        manifest::is_disabled(&self.disabled, name)
    }

    pub fn dependents(&self, name: &str) -> Vec<String> {
        resolve::dependents(&self.found, name)
    }

    pub fn failures(&self) -> Vec<Failure> {
        failures(&self.status, &self.health)
    }

    pub fn is_recommended(&self, name: &str) -> bool {
        self.recommended.iter().any(|r| r == name)
    }
}

/// One plugin available in the build output.
pub struct Available {
    pub manifest: Manifest,
    pub installed: Option<Version>,
}

impl Available {
    pub fn change(&self) -> Change {
        match &self.installed {
            None => Change::New,
            Some(installed) => match self.manifest.version.cmp(installed) {
                std::cmp::Ordering::Greater => Change::Upgrade,
                std::cmp::Ordering::Less => Change::Downgrade,
                std::cmp::Ordering::Equal => Change::Same,
            },
        }
    }
}

/// The build output's plugins, compared with the installed ones.
pub struct BuildListing {
    pub dir: PathBuf,
    pub plugins: Vec<Available>,
    pub errors: Vec<String>,
}

impl BuildListing {
    /// From the manifests of `build_plugins`, already read.
    pub fn of(build_plugins: &Path, (available, errors): (Manifests, Vec<String>), installed: &Manifests) -> BuildListing {
        let plugins = available
            .into_values()
            .map(|manifest| {
                let installed = installed.get(&manifest.name).map(|m| m.version.clone());
                Available { manifest, installed }
            })
            .collect();
        BuildListing { dir: build_plugins.to_owned(), plugins, errors }
    }
}

/// What the process poll found.
///
/// Two notions of "running": `running` is folder-wide (any exe of the client folder) and locks changes, because the
/// plugin DLLs are per folder and stay locked by whichever exe loaded them. `launched` is the chosen exe only, and
/// drives the Run button and the running indicator.
#[derive(Default, Clone, PartialEq)]
pub struct GameState {
    pub running: Vec<GameProcess>,
    /// Instances of the chosen exe itself.
    pub launched: Vec<GameProcess>,
    /// Live image of the pid in status.txt.
    pub recorded_image: Option<PathBuf>,
}

/// Polls the process table about once a second for the current client folder and game exe.
pub struct ProcessWatch {
    pub processes: Arc<Mutex<Processes>>,
    state: Arc<Mutex<GameState>>,
    /// The client folder and the chosen exe (empty when none is chosen).
    target: Arc<Mutex<(PathBuf, PathBuf)>>,
    stop: Arc<AtomicBool>,
}

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
}

/// The client folder of a game exe; empty when no exe is chosen.
pub fn client_of(exe: &Path) -> PathBuf {
    exe.parent().map(Path::to_owned).unwrap_or_default()
}

fn poll(processes: &Processes, (client, exe): &(PathBuf, PathBuf)) -> GameState {
    let status = Status::read(&client.join("plugins"));
    let pid = status.pid();
    GameState {
        running: if client.as_os_str().is_empty() { Vec::new() } else { processes.game(client, &status) },
        launched: if exe.as_os_str().is_empty() { Vec::new() } else { processes.instances(exe) },
        recorded_image: if pid != 0 { processes.image(pid).map(Path::to_owned) } else { None },
    }
}

impl ProcessWatch {
    pub fn start(ctx: egui::Context, client: PathBuf, exe: PathBuf) -> ProcessWatch {
        let processes = Processes::new();
        let target = (client, exe);
        let first = poll(&processes, &target);
        let watch = ProcessWatch {
            processes: Arc::new(Mutex::new(processes)),
            state: Arc::new(Mutex::new(first)),
            target: Arc::new(Mutex::new(target)),
            stop: Arc::new(AtomicBool::new(false)),
        };
        let (processes, state, target, stop) =
            (watch.processes.clone(), watch.state.clone(), watch.target.clone(), watch.stop.clone());
        std::thread::Builder::new()
            .name("process-poll".into())
            .spawn(move || {
                while !stop.load(Ordering::Relaxed) {
                    std::thread::sleep(Duration::from_millis(1000));
                    let target = lock(&target).clone();
                    let next = {
                        let mut processes = lock(&processes);
                        processes.refresh();
                        poll(&processes, &target)
                    };
                    let mut current = lock(&state);
                    if *current != next {
                        *current = next;
                        ctx.request_repaint();
                    }
                }
            })
            .expect("spawning the process poll thread");
        watch
    }

    pub fn state(&self) -> GameState {
        lock(&self.state).clone()
    }

    pub fn set_target(&self, client: PathBuf, exe: PathBuf) {
        let target = (client, exe);
        let mut processes = lock(&self.processes);
        processes.refresh();
        *lock(&self.state) = poll(&processes, &target);
        *lock(&self.target) = target;
    }

    /// The process table refreshed now, for a mutation's running-game check.
    pub fn fresh(&self) -> MutexGuard<'_, Processes> {
        let mut processes = lock(&self.processes);
        processes.refresh();
        processes
    }
}

impl Drop for ProcessWatch {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Relaxed);
    }
}

/// The state of the files directly in `directories`: their names, sizes and times. A change event that leaves it as it
/// was at the last reload is about something already shown, such as the manager's own write.
pub fn fingerprint(directories: &[&Path]) -> u64 {
    use std::hash::{DefaultHasher, Hash, Hasher};
    let mut state = 0u64;
    for directory in directories {
        let Ok(entries) = std::fs::read_dir(directory) else { continue };
        for entry in entries.flatten() {
            let mut hash = DefaultHasher::new();
            (directory, entry.file_name()).hash(&mut hash);
            if let Ok(meta) = entry.metadata() {
                (meta.len(), meta.modified().ok(), meta.created().ok()).hash(&mut hash);
            }
            state = state.wrapping_add(hash.finish());  // in any order
        }
    }
    state
}

/// Watches a plugins/ directory (and the client dir, so a plugins/ created later is noticed).
pub struct FileWatch {
    _watcher: Option<RecommendedWatcher>,
    dirty: Arc<AtomicBool>,
    pub error: Option<String>,
}

impl FileWatch {
    pub fn start(ctx: egui::Context, client: &Path, extra: Option<&Path>) -> FileWatch {
        let dirty = Arc::new(AtomicBool::new(false));
        let flag = dirty.clone();
        let created = notify::recommended_watcher(move |event: notify::Result<notify::Event>| {
            if event.is_ok_and(|event| !event.kind.is_access()) {
                flag.store(true, Ordering::Relaxed);
                ctx.request_repaint_after(Duration::from_millis(120));
            }
        });
        let mut error = None;
        let watcher = match created {
            Ok(mut watcher) => {
                let plugins = client.join("plugins");
                let target = if plugins.is_dir() { plugins } else { client.to_owned() };
                if target.is_dir() {
                    if let Err(e) = watcher.watch(&target, RecursiveMode::NonRecursive) {
                        error = Some(t!("watch.cannot", path = target.display(), error = e));
                    }
                }
                if let Some(extra) = extra.filter(|dir| dir.is_dir()) {
                    let _ = watcher.watch(extra, RecursiveMode::NonRecursive);
                }
                Some(watcher)
            }
            Err(e) => {
                error = Some(t!("watch.unavailable", error = e));
                None
            }
        };
        FileWatch { _watcher: watcher, dirty, error }
    }

    /// Whether files changed since the last call.
    pub fn take(&self) -> bool {
        self.dirty.swap(false, Ordering::Relaxed)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn found(plugins: &[(&str, &str, &[(&str, &str)])]) -> Manifests {
        plugins
            .iter()
            .map(|(name, version, depends)| {
                let depends = depends
                    .iter()
                    .map(|(dependency, range)| manifest::Dependency {
                        name: (*dependency).to_owned(),
                        text: (*range).to_owned(),
                        range: Range::parse(range).unwrap(),
                    })
                    .collect();
                let manifest = Manifest {
                    path: PathBuf::new(),
                    name: (*name).to_owned(),
                    category: "T".to_owned(),
                    version: Version::parse(version).unwrap(),
                    description: String::new(),
                    previews: Vec::new(),
                    live: false,
                    depends,
                    conflicts: Vec::new(),
                    settings: Vec::new(),
                };
                ((*name).to_owned(), manifest)
            })
            .collect()
    }

    fn shown(found: &Manifests, disabled: &[&str], status: &str, live: bool, name: &str) -> Health {
        let dlls: Vec<String> = found.keys().cloned().collect();
        let disabled: Vec<String> = disabled.iter().map(|name| (*name).to_owned()).collect();
        let predicted = resolve::predict_from(found, &dlls, &disabled);
        health(found, &predicted, &Status::parse(status), live, name)
    }

    #[test]
    fn a_fingerprint_changes_with_any_file() {
        let dir = std::env::temp_dir().join(format!("ro-plugins-fingerprint-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("disabled.txt"), "A\n").unwrap();
        let first = fingerprint(&[&dir]);
        assert_eq!(first, fingerprint(&[&dir]));
        std::fs::write(dir.join("disabled.txt"), "A\nB\n").unwrap();
        let edited = fingerprint(&[&dir]);
        assert_ne!(first, edited);
        std::fs::write(dir.join("New.toml"), "").unwrap();
        assert_ne!(edited, fingerprint(&[&dir]));
        std::fs::remove_file(dir.join("New.toml")).unwrap();
        assert_eq!(edited, fingerprint(&[&dir]));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn ranges_read_the_way_they_were_written() {
        for (comparators, written) in [
            (">=1.2.0 <2.0.0-0", "^1.2.0"),
            (">=0.1.0 <0.2.0-0", "^0.1.0"),
            (">=1.2.3 <1.3.0-0", "~1.2.3"),
            ("=1.0.0", "1.0.0"),
            (">=0.0.0", "any version"),
            (">=1.0.0 <3.0.0-0", "1.0.0 or newer, below 3.0.0"),
            (">=1.0.0 <2.0.0-0 || >=3.0.0 <4.0.0-0", "^1.0.0 or ^3.0.0"),
            (">1.0.0", ">1.0.0"),
        ] {
            assert_eq!(human_range(&Range::parse(comparators).unwrap()), written, "{comparators}");
        }
    }

    #[test]
    fn one_status_merges_the_files_and_the_last_run() {
        let plugins = found(&[("Base", "1.1.0", &[]), ("Effects", "0.1.0", &[("Base", ">=1.0.0 <2.0.0-0")])]);
        let ran = "RoPluginHost\t1.1.0\tpid 1\nBase\t1.1.0\tloaded\t\t\nEffects\t0.1.0\tfailed-init\tRoPlugin_Init returned false\t\n";
        assert_eq!(shown(&plugins, &[], ran, false, "Base"), Health::new(Tone::Good, "status.active", None));
        assert_eq!(shown(&plugins, &[], ran, false, "Effects").label, "status.failed_start");

        // A version the game has not started with yet is not "Active", whatever the last run recorded.
        let older = "RoPluginHost\t1.1.0\tpid 1\nBase\t1.0.0\tloaded\t\t\n";
        let ready = shown(&plugins, &[], older, false, "Base");
        assert_eq!((ready.tone, ready.label), (Tone::Info, "status.ready"));

        let blocked = shown(&plugins, &["Base"], ran, false, "Effects");
        assert_eq!(blocked, Health::new(Tone::Warn, "status.blocked", Some("Needs Base, which is turned off.".to_owned())));
        assert_eq!(shown(&plugins, &["Base"], ran, false, "Base"), Health::new(Tone::Off, "status.off", None));

        let wrong = found(&[("Base", "0.9.0", &[]), ("Effects", "0.1.0", &[("Base", ">=1.0.0 <2.0.0-0")])]);
        assert_eq!(shown(&wrong, &[], "", false, "Effects").detail.as_deref(), Some("Needs Base ^1.0.0, but 0.9.0 is installed."));
        let alone = found(&[("Effects", "0.1.0", &[("Base", ">=1.0.0 <2.0.0-0")])]);
        assert_eq!(shown(&alone, &[], "", false, "Effects").detail.as_deref(), Some("Needs Base, which isn't installed."));
    }

    #[test]
    fn both_sides_of_a_conflict_need_attention() {
        let mut plugins = found(&[("High", "1.0.0", &[]), ("Low", "1.0.0", &[]), ("Other", "1.0.0", &[])]);
        plugins.get_mut("Low").unwrap().conflicts = vec!["High".to_owned()];
        let winner = shown(&plugins, &[], "", false, "High");
        assert!(winner.needs_attention(), "{winner:?}");
        assert_eq!(winner.detail.as_deref(), Some("Loads, but conflicts with Low, which can't load while this one is on. Turn one off."));
        assert!(shown(&plugins, &[], "", false, "Low").needs_attention());
        assert!(!shown(&plugins, &[], "", false, "Other").needs_attention());
        // Turning the loser off ends the conflict for both.
        assert!(!shown(&plugins, &["Low"], "", false, "High").needs_attention());
    }

    #[test]
    fn failures_name_the_reason_and_whether_update_fixes_it() {
        let plugins = found(&[("A", "1.0.0", &[]), ("B", "1.0.0", &[]), ("C", "1.0.0", &[]), ("D", "2.0.0", &[])]);
        let text = "RoPluginHost\t1.0.0\tpid 1\nA\t1.0.0\tfailed-load\tbuilt for a different Ragexe.exe: missing ?Foo@@\t\n\
B\t1.0.0\tfailed-init\tRoPlugin_Init returned false\t\nC\t1.0.0\tloaded\t\t\nD\t1.0.0\tfailed-load\tLoadLibrary 126\t\n";
        let dlls: Vec<String> = plugins.keys().cloned().collect();
        let predicted = resolve::predict_from(&plugins, &dlls, &[]);
        let status = Status::parse(text);
        let health = plugins.keys().map(|name| (name.clone(), health(&plugins, &predicted, &status, false, name))).collect();
        // D failed with an older version than the one installed now: not a failure any more.
        assert_eq!(
            failures(&status, &health),
            [
                Failure { name: "A".into(), reason: "built for a different Ragexe.exe".into(), label: "status.failed_load", other_exe: true },
                Failure { name: "B".into(), reason: String::new(), label: "status.failed_start", other_exe: false },
            ]
        );
    }
}
