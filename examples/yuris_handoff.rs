//! Kernel-shaped handoff: shared wgpu device -> Serica player -> RGBA view.
//!
//! ```text
//! YURIS_EMOTE_SAMPLE=model.psb [YURIS_EMOTE_KEY=0x...] \
//!   cargo run --release --example yuris_handoff
//! ```

use std::process::ExitCode;

use yu_emote::player::{EMOTE_UPDATE_MAX_DELTA_MS, EmoteDevice, EmoteDeviceOptions};
use yu_emote::yuris::{Capability, EmoteArg, YurisEmote};

fn sample() -> Option<Vec<u8>> {
    let path = std::env::var("YURIS_EMOTE_SAMPLE").ok()?;
    Some(std::fs::read(path).expect("read YURIS_EMOTE_SAMPLE"))
}

fn key() -> Option<u32> {
    let raw = std::env::var("YURIS_EMOTE_KEY").ok()?;
    let trimmed = raw.trim();
    if let Some(hex) = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        u32::from_str_radix(hex, 16).ok()
    } else {
        trimmed.parse().ok()
    }
}

fn run() -> Result<(), Box<dyn std::error::Error>> {
    let Some(bytes) = sample() else {
        eprintln!("SKIP: set YURIS_EMOTE_SAMPLE to a PSB file");
        return Ok(());
    };

    // The kernel already owns one wgpu device/queue. Reuse it here instead of
    // creating a second device; this is the same call the kernel makes.
    let (device, _info) = EmoteDevice::headless(EmoteDeviceOptions {
        screen: [800, 600],
        ..EmoteDeviceOptions::default()
    })?;
    let mut player = device.create_player(&bytes, key(), None)?;
    player.set_canvas(800, 600);

    // One YU-RIS `EMOTE` call: BUST/HAIR/PARTS/SMOOTH are passed through as
    // PSB variables when the model exposes them. Parameter names the model
    // does not expose are reported, not silently reinterpreted.
    let mut state = YurisEmote::new(Capability::Ready);
    state.apply_emote([
        ("BUST", EmoteArg::Int(128)),
        ("HAIR", EmoteArg::Int(128)),
        ("PARTS", EmoteArg::Int(128)),
        ("SMOOTH", EmoteArg::Int(1)),
    ])?;
    let report = player.apply_yuris_emote(&state, 0.0)?;

    // A string parameter names a timeline. The adapter plays it when the label
    // exists; otherwise it stays in `skipped_strings`.
    if let Some(timeline) = player.main_timeline_label_at(0) {
        let mut animation = YurisEmote::new(Capability::Ready);
        animation.apply_emote([("ANIMATION", EmoteArg::from(timeline.as_str()))])?;
        player.apply_yuris_emote(&animation, 16.0)?;
    }

    // 16 ms per tick, using the official YU-RIS delta clock rules.
    for _ in 0..30 {
        player.update_milliseconds(16.0)?;
    }

    let frame = player.render()?;
    let pixels = player.read_frame(&frame)?;
    let covered = pixels.chunks_exact(4).filter(|pixel| pixel[3] != 0).count();
    println!(
        "{}",
        serde_json::to_string_pretty(&serde_json::json!({
            "canvas": [frame.width, frame.height],
            "covered": covered,
            "applied": report.applied_variables,
            "skipped": report.skipped_variables,
            "playing": player.playing_timeline_count(),
            "animating": player.is_animating(),
            "update_max_delta_ms": EMOTE_UPDATE_MAX_DELTA_MS,
        }))?
    );
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::FAILURE
        }
    }
}
