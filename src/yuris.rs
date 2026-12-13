//! YU-RIS adapter state for `EMOTE` / `EMOTEINFO`.
//!
//! This module is deliberately separate from the data layer. YU-RIS has its
//! own task scheduler, suspension rules and redraw policy; the adapter keeps
//! those concerns here so the E-mote core can stay renderer- and engine-neutral.
//!
//! Evidence status (see the kernel's `docs/emote-parity.md`):
//!
//! - `EMOTE` observed parameters in the ERIS corpus: `BUST`, `HAIR`, `PARTS`,
//!   `SMOOTH` (numeric). Unknown parameters are recorded, not guessed.
//! - `EMOTEINFO` fields observed in the official ERIS wrappers: `ANIMATION`
//!   (is the player animating), `LABEL` + `PLAY` (is that timeline playing) and
//!   `DATA` (host-owned E-mote data ID). The host adapter maps those to
//!   [`crate::EmotePlayer`] queries; this module's numeric `query_info` remains
//!   limited to the evidenced variable set and returns
//!   [`EmoteError::UnsupportedInfo`] for anything else.
//! - `SYSTEMINFO[EMOTE]` is a capability bit. [`Capability::Ready`] means the
//!   vendored runtime and renderer are linked; [`Capability::DataOnly`] keeps
//!   scripted animation disabled while still allowing inspection.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt;

use serde::Serialize;

use crate::error::EmoteError;

/// Numeric parameter names observed in the ERIS corpus.
pub const KNOWN_NUMERIC: [&str; 4] = ["BUST", "HAIR", "PARTS", "SMOOTH"];

/// E-mote runtime capability, mirrored to `SYSTEMINFO[EMOTE]`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub enum Capability {
    /// No E-mote plugin/runtime available (report `0` to scripts).
    Unavailable,
    /// PSB data can be parsed/inspected, but no character can be rendered.
    DataOnly,
    /// A renderer is available and animation may advance.
    Ready,
}

impl Capability {
    /// Map the official engine's `LoadLibrary("YSEmote.dll")` result to a
    /// capability. Loading the DLL proves a runtime exists; without our own
    /// renderer we still stop at [`Capability::DataOnly`].
    pub const fn from_plugin_loaded(loaded: bool) -> Self {
        if loaded {
            Self::DataOnly
        } else {
            Self::Unavailable
        }
    }

    /// Name used in diagnostics.
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Unavailable => "unavailable",
            Self::DataOnly => "data_only",
            Self::Ready => "ready",
        }
    }
}

impl fmt::Display for Capability {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.as_str())
    }
}

/// One evaluated `EMOTE` argument.
#[derive(Debug, Clone, PartialEq)]
pub enum EmoteArg {
    /// Integer value.
    Int(i64),
    /// Floating-point value.
    Float(f64),
    /// String value (e.g. a timeline name); stored but not interpreted yet.
    Str(String),
}

impl From<i64> for EmoteArg {
    fn from(value: i64) -> Self {
        Self::Int(value)
    }
}

impl From<f64> for EmoteArg {
    fn from(value: f64) -> Self {
        Self::Float(value)
    }
}

impl From<String> for EmoteArg {
    fn from(value: String) -> Self {
        Self::Str(value)
    }
}

impl From<&str> for EmoteArg {
    fn from(value: &str) -> Self {
        Self::Str(value.to_string())
    }
}

/// One parsed YU-RIS `EMOTE` command.
#[derive(Debug, Clone, PartialEq)]
pub struct EmoteRequest {
    /// Target player or standing-picture layer, when the command addresses one.
    pub id: Option<String>,
    /// Ordered actions carried by the command.
    pub actions: Vec<EmoteAction>,
    /// Global tuning carried by an `EMOTE` command without an ID.
    pub config: EmoteConfig,
    /// Parameter names that were not consumed.
    pub ignored: Vec<String>,
}

/// One action carried by an `EMOTE` command.
#[derive(Debug, Clone, PartialEq)]
pub enum EmoteAction {
    /// Finish the current transition.
    Skip,
    /// Set a numeric variable with an optional fade.
    Variable {
        /// Variable label.
        name: String,
        /// Target value.
        value: f32,
        /// Fade duration in milliseconds.
        fade_ms: f32,
    },
    /// Start a timeline.
    Play {
        /// Timeline label.
        label: String,
        /// Whether the timeline is layered over the current pose.
        difference: bool,
        /// Fade duration in milliseconds.
        fade_ms: f32,
        /// Blend ratio in `0.0..=1.0`, when supplied.
        ratio: Option<f32>,
    },
    /// Stop a timeline.
    Stop {
        /// Timeline label.
        label: String,
        /// Fade-out duration in milliseconds.
        fade_ms: f32,
    },
}

/// Global character tuning carried by an `EMOTE` command without an ID.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct EmoteConfig {
    /// Hair sway scale, `0..=256`.
    pub hair: Option<f32>,
    /// Bust sway scale, `0..=256`.
    pub bust: Option<f32>,
    /// Parts sway scale, `0..=256`.
    pub parts: Option<f32>,
    /// Smoothing flag; any non-zero value enables it.
    pub smooth: Option<f32>,
}

impl EmoteConfig {
    /// Whether this configuration carries any field.
    pub fn is_empty(&self) -> bool {
        self.hair.is_none() && self.bust.is_none() && self.parts.is_none() && self.smooth.is_none()
    }
}

/// One parsed `EMOTEINFO` query.
#[derive(Debug, Clone, PartialEq)]
pub struct EmoteInfoRequest {
    /// Target player or standing-picture layer.
    pub id: Option<String>,
    /// Query whether any timeline is active.
    pub animation: bool,
    /// Query whether this timeline is active.
    pub label: Option<String>,
    /// Parameter names that were not consumed.
    pub ignored: Vec<String>,
}

impl EmoteRequest {
    /// Parse one `EMOTE` argument list into typed actions.
    pub fn parse<'a, I>(params: I) -> Result<Self, EmoteError>
    where
        I: IntoIterator<Item = (&'a str, EmoteArg)>,
    {
        let args: BTreeMap<&str, EmoteArg> = params.into_iter().collect();
        let mut request = Self {
            id: None,
            actions: Vec::new(),
            config: EmoteConfig::default(),
            ignored: Vec::new(),
        };
        let mut used: BTreeSet<&str> = BTreeSet::new();

        if let Some(value) = args.get("ID") {
            request.id = Some(text_arg(value).ok_or_else(|| wrong_type("ID"))?.to_string());
            used.insert("ID");
        }

        if let Some(value) = args.get("HAIR") {
            request.config.hair = Some(number_arg_value(value).ok_or_else(|| wrong_type("HAIR"))?);
            used.insert("HAIR");
        }
        if let Some(value) = args.get("BUST") {
            request.config.bust = Some(number_arg_value(value).ok_or_else(|| wrong_type("BUST"))?);
            used.insert("BUST");
        }
        if let Some(value) = args.get("PARTS") {
            request.config.parts =
                Some(number_arg_value(value).ok_or_else(|| wrong_type("PARTS"))?);
            used.insert("PARTS");
        }
        if let Some(value) = args.get("SMOOTH") {
            request.config.smooth =
                Some(number_arg_value(value).ok_or_else(|| wrong_type("SMOOTH"))?);
            used.insert("SMOOTH");
        }

        if args
            .get("SKIP")
            .is_some_and(|value| integer_arg(value).is_some_and(|value| value != 0))
        {
            request.actions.push(EmoteAction::Skip);
            used.insert("SKIP");
        }

        if let Some(value) = args.get("VAR") {
            let name = text_arg(value)
                .ok_or_else(|| wrong_type("VAR"))?
                .to_string();
            let target = args
                .get("VAR2")
                .ok_or_else(|| wrong_type("VAR2"))
                .and_then(|value| number_arg_value(value).ok_or_else(|| wrong_type("VAR2")))?;
            if let Some(count) = args.get("VARNUM").and_then(integer_arg) {
                if count != 1 {
                    return Err(EmoteError::UnsupportedFeature("EMOTE VARNUM"));
                }
            }
            let fade_ms = args.get("TIME").and_then(number_arg_value).unwrap_or(0.0);
            request.actions.push(EmoteAction::Variable {
                name,
                value: target,
                fade_ms,
            });
            used.extend(["VAR", "VAR2", "VARNUM", "TIME"]);
        }

        if let Some(label) = args.get("LABEL").and_then(text_arg) {
            let label = label.to_string();
            if let Some(mode) = args.get("PLAY").and_then(integer_arg) {
                let difference = match mode {
                    1 => false,
                    2 => true,
                    _ => return Err(EmoteError::UnsupportedFeature("EMOTE PLAY mode")),
                };
                let fade_ms = args.get("TIME").and_then(number_arg_value).unwrap_or(0.0);
                let ratio = args.get("RATIO").and_then(number_arg_value).map(|value| {
                    if value.is_finite() {
                        (value / 100.0).clamp(0.0, 1.0)
                    } else {
                        0.0
                    }
                });
                request.actions.push(EmoteAction::Play {
                    label,
                    difference,
                    fade_ms,
                    ratio,
                });
                used.extend(["LABEL", "PLAY", "TIME", "RATIO"]);
            } else if let Some(mode) = args.get("STOP").and_then(integer_arg) {
                let fade_ms = match mode {
                    1 => 0.0,
                    2 => args.get("TIME").and_then(number_arg_value).unwrap_or(0.0),
                    _ => return Err(EmoteError::UnsupportedFeature("EMOTE STOP mode")),
                };
                request.actions.push(EmoteAction::Stop { label, fade_ms });
                used.extend(["LABEL", "STOP", "TIME"]);
            } else {
                used.insert("LABEL");
            }
        }

        request.ignored = args
            .keys()
            .filter(|name| !used.contains(**name))
            .map(|name| (*name).to_string())
            .collect();
        Ok(request)
    }
}

impl EmoteInfoRequest {
    /// Parse one `EMOTEINFO` argument list.
    pub fn parse<'a, I>(params: I) -> Result<Self, EmoteError>
    where
        I: IntoIterator<Item = (&'a str, EmoteArg)>,
    {
        let args: BTreeMap<&str, EmoteArg> = params.into_iter().collect();
        let mut request = Self {
            id: None,
            animation: false,
            label: None,
            ignored: Vec::new(),
        };
        let mut used: BTreeSet<&str> = BTreeSet::new();

        if let Some(value) = args.get("ID") {
            request.id = Some(text_arg(value).ok_or_else(|| wrong_type("ID"))?.to_string());
            used.insert("ID");
        }
        if args
            .get("ANIMATION")
            .is_some_and(|value| integer_arg(value).is_some_and(|value| value != 0))
        {
            request.animation = true;
            used.insert("ANIMATION");
        }
        if let Some(label) = args.get("LABEL").and_then(text_arg) {
            request.label = Some(label.to_string());
            used.insert("LABEL");
            if args.contains_key("PLAY") {
                used.insert("PLAY");
            }
        }
        // `LET` is a write target owned by the caller; it is not a query field.
        used.insert("LET");
        request.ignored = args
            .keys()
            .filter(|name| !used.contains(**name))
            .map(|name| (*name).to_string())
            .collect();
        if !request.animation && request.label.is_none() {
            return Err(EmoteError::UnsupportedInfo("EMOTEINFO".to_string()));
        }
        Ok(request)
    }
}

fn wrong_type(name: &str) -> EmoteError {
    EmoteError::UnsupportedParameterType {
        name: name.to_string(),
    }
}

fn text_arg(value: &EmoteArg) -> Option<&str> {
    match value {
        EmoteArg::Str(value) => Some(value),
        _ => None,
    }
}

fn number_arg_value(value: &EmoteArg) -> Option<f32> {
    match value {
        EmoteArg::Int(value) => Some(*value as f32),
        EmoteArg::Float(value) => Some(*value as f32),
        EmoteArg::Str(_) => None,
    }
}

fn integer_arg(value: &EmoteArg) -> Option<i64> {
    match value {
        EmoteArg::Int(value) => Some(*value),
        EmoteArg::Float(value) if value.is_finite() && value.fract() == 0.0 => Some(*value as i64),
        EmoteArg::Float(_) | EmoteArg::Str(_) => None,
    }
}

/// YU-RIS-side E-mote state: parameters, capability, suspension, dirty flag.
#[derive(Debug, Clone)]
pub struct YurisEmote {
    capability: Capability,
    variables: BTreeMap<String, f64>,
    strings: BTreeMap<String, String>,
    unknown: BTreeSet<String>,
    suspended: bool,
    dirty: bool,
    clock_ms: u64,
}

impl Default for YurisEmote {
    fn default() -> Self {
        Self::new(Capability::Unavailable)
    }
}

impl YurisEmote {
    /// Create an adapter with an explicit capability.
    pub fn new(capability: Capability) -> Self {
        Self {
            capability,
            variables: BTreeMap::new(),
            strings: BTreeMap::new(),
            unknown: BTreeSet::new(),
            suspended: false,
            dirty: true,
            clock_ms: 0,
        }
    }

    /// Current capability.
    pub const fn capability(&self) -> Capability {
        self.capability
    }

    /// Update the capability (e.g. when a plugin becomes available).
    pub fn set_capability(&mut self, capability: Capability) {
        self.capability = capability;
    }

    /// Apply one `EMOTE` call.
    ///
    /// Known numeric parameters are stored; unknown names are recorded in
    /// [`Self::unknown_parameters`] and ignored (the YU-RIS contract consumes
    /// by name). A known numeric parameter passed as a string is a conformance
    /// error rather than a silent coercion.
    pub fn apply_emote<'a, I>(&mut self, params: I) -> Result<(), EmoteError>
    where
        I: IntoIterator<Item = (&'a str, EmoteArg)>,
    {
        for (name, arg) in params {
            if !KNOWN_NUMERIC.contains(&name) {
                if let EmoteArg::Str(value) = &arg {
                    self.strings.insert(name.to_string(), value.clone());
                }
                self.unknown.insert(name.to_string());
                continue;
            }
            match arg {
                EmoteArg::Int(value) => {
                    self.variables.insert(name.to_string(), value as f64);
                }
                EmoteArg::Float(value) => {
                    self.variables.insert(name.to_string(), value);
                }
                EmoteArg::Str(_) => {
                    return Err(EmoteError::UnsupportedParameterType {
                        name: name.to_string(),
                    });
                }
            }
            self.dirty = true;
        }
        Ok(())
    }

    /// Query `EMOTEINFO` fields.
    ///
    /// Only the observed numeric parameter set is supported. Missing or
    /// unverified fields return [`EmoteError::UnsupportedInfo`]; the adapter
    /// does not invent defaults.
    pub fn query_info(&self, fields: &[&str]) -> Result<BTreeMap<String, EmoteArg>, EmoteError> {
        let mut out = BTreeMap::new();
        for field in fields {
            if !KNOWN_NUMERIC.contains(field) {
                return Err(EmoteError::UnsupportedInfo((*field).to_string()));
            }
            let Some(value) = self.variables.get(*field) else {
                return Err(EmoteError::UnsupportedInfo((*field).to_string()));
            };
            out.insert((*field).to_string(), number_arg(*value));
        }
        Ok(out)
    }

    /// Freeze the animation clock (YU-RIS task suspension).
    pub fn suspend(&mut self) {
        self.suspended = true;
    }

    /// Resume the animation clock.
    pub fn resume(&mut self) {
        self.suspended = false;
    }

    /// Whether the animation clock is suspended.
    pub const fn is_suspended(&self) -> bool {
        self.suspended
    }

    /// Advance the deterministic clock by `dt_ms`.
    ///
    /// Returns `true` when the character state advanced and a redraw is
    /// required. Suspended, non-ready, or zero-length ticks do nothing; the
    /// host can skip E-mote work when this returns `false`.
    pub fn tick(&mut self, dt_ms: u32) -> bool {
        if self.capability != Capability::Ready || self.suspended || dt_ms == 0 {
            return false;
        }
        self.clock_ms = self.clock_ms.saturating_add(u64::from(dt_ms));
        self.dirty = true;
        true
    }

    /// Take the pending redraw flag (clears it).
    pub fn take_dirty(&mut self) -> bool {
        std::mem::take(&mut self.dirty)
    }

    /// Recorded numeric variables.
    pub fn variables(&self) -> &BTreeMap<String, f64> {
        &self.variables
    }

    /// Recorded string parameters (timeline names etc.), not interpreted yet.
    pub fn strings(&self) -> &BTreeMap<String, String> {
        &self.strings
    }

    /// Names seen in `EMOTE` that are not in [`KNOWN_NUMERIC`].
    pub fn unknown_parameters(&self) -> &BTreeSet<String> {
        &self.unknown
    }

    /// Current animation clock in milliseconds.
    pub const fn clock_ms(&self) -> u64 {
        self.clock_ms
    }

    /// Reset the clock and dirty flag (not the recorded parameters).
    pub fn reset_clock(&mut self) {
        self.clock_ms = 0;
        self.dirty = true;
    }
}

fn number_arg(value: f64) -> EmoteArg {
    if value.is_finite()
        && value.fract() == 0.0
        && value >= i64::MIN as f64
        && value <= i64::MAX as f64
    {
        EmoteArg::Int(value as i64)
    } else {
        EmoteArg::Float(value)
    }
}
