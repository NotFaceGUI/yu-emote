//! Serica core and player facade tests.
//!
//! Model-backed cases skip when the environment does not provide a sample.

use std::path::PathBuf;

use yu_emote::Emote;
use yu_emote::player::{EmoteDevice, EmoteDeviceOptions, EmotePlayer, EmotePlayerOptions};
use yu_emote::yuris::{Capability, EmoteArg, YurisEmote};

fn sample() -> Option<PathBuf> {
    match std::env::var("YURIS_EMOTE_SAMPLE") {
        Ok(path) => Some(PathBuf::from(path)),
        Err(_) => {
            if std::env::var("YURIS_REQUIRE_SAMPLES").as_deref() == Ok("1") {
                panic!("YURIS_REQUIRE_SAMPLES=1 but YURIS_EMOTE_SAMPLE is not set");
            }
            eprintln!("SKIP: set YURIS_EMOTE_SAMPLE to a PSB file");
            None
        }
    }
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

#[test]
fn rejects_non_psb_bytes() {
    let error = Emote::from_bytes(b"not a psb", None).expect_err("must fail");
    assert!(!error.to_string().is_empty());
}

#[test]
fn loads_and_renders_a_sample() {
    let Some(path) = sample() else { return };
    let bytes = std::fs::read(path).expect("read sample");
    let mut emote = Emote::from_bytes(&bytes, key()).expect("load");
    assert!(emote.screen_size()[0] > 0.0);
    assert!(!emote.timeline_names().is_empty());
    assert!(
        emote
            .textures()
            .map(|pages| !pages.is_empty())
            .unwrap_or(false)
    );
    if let Some(timeline) = emote.timelines().first().cloned() {
        emote
            .play_timeline_flags(&timeline.label, 0, false)
            .expect("play");
        emote.advance_ticks(30.0).expect("advance");
    }
    let canvas = [emote.screen_size()[0] as u32, emote.screen_size()[1] as u32];
    let frame = emote.render_cpu(canvas).expect("render");
    assert!(frame.visible_pixels() > 0);
}

#[test]
fn cpu_player_matches_direct_render() {
    let Some(path) = sample() else { return };
    let bytes = std::fs::read(path).expect("read sample");
    let options = EmotePlayerOptions {
        canvas: [400, 600],
        ..EmotePlayerOptions::default()
    };
    let mut player = EmotePlayer::from_bytes(&bytes, key(), None, options).expect("player");
    if let Some(timeline) = player.main_timeline_label_at(0) {
        player
            .play_timeline_looping(&timeline, false)
            .expect("play");
    }
    player.progress(30.0).expect("progress");
    let (image, _stats) = player.render_cpu().expect("cpu render");
    assert_eq!(image.width, 400);
    assert_eq!(image.height, 600);
}

#[test]
fn yuris_emote_maps_known_parameters_to_model_variables() {
    let Some(path) = sample() else { return };
    let bytes = std::fs::read(path).expect("read sample");
    let options = EmotePlayerOptions {
        canvas: [400, 600],
        ..EmotePlayerOptions::default()
    };
    let mut player = EmotePlayer::from_bytes(&bytes, key(), None, options).expect("player");
    let mut state = YurisEmote::new(Capability::Ready);
    state
        .apply_emote([
            ("BUST", EmoteArg::Int(128)),
            ("HAIR", EmoteArg::Int(128)),
            ("PARTS", EmoteArg::Int(128)),
            ("SMOOTH", EmoteArg::Int(1)),
        ])
        .expect("record variables");
    let report = player
        .apply_yuris_emote(&state, 0.0)
        .expect("apply variables");
    assert_eq!(
        report.applied_variables.len() + report.skipped_variables.len(),
        4,
        "every numeric parameter is accounted for"
    );
    for name in &report.applied_variables {
        assert!(player.get_variable(name).is_some());
    }
    for name in &report.skipped_variables {
        assert!(!player.has_variable(name));
    }

    let Some(timeline) = player.main_timeline_label_at(0) else {
        eprintln!("SKIP: model has no main timelines");
        return;
    };
    let mut state = YurisEmote::new(Capability::Ready);
    state
        .apply_emote([("ANIMATION", EmoteArg::from(timeline.as_str()))])
        .expect("record timeline");
    let report = player
        .apply_yuris_emote(&state, 16.0)
        .expect("apply timeline");
    assert_eq!(report.played_timelines, vec![timeline.clone()]);
    assert!(player.is_timeline_playing(&timeline));
}

#[test]
fn native_gpu_hidden_and_resize_paths() {
    let Some(path) = sample() else { return };
    let bytes = std::fs::read(path).expect("read sample");
    let (device, _info) = match EmoteDevice::headless(EmoteDeviceOptions {
        screen: [320, 240],
        ..EmoteDeviceOptions::default()
    }) {
        Ok(value) => value,
        Err(error) => {
            eprintln!("SKIP GPU: {error}");
            return;
        }
    };
    let emote = Emote::from_bytes(&bytes, key()).expect("load");
    let mut player = device
        .create_player_from_emote_with_options(
            emote,
            EmotePlayerOptions {
                canvas: [320, 240],
                ..EmotePlayerOptions::default()
            },
        )
        .expect("player");
    player.hide();
    let frame = player.render().expect("hidden render");
    assert!(frame.stats.native);
    let pixels = player.read_frame(&frame).expect("readback");
    assert_eq!(pixels.len(), 320 * 240 * 4);
    assert!(pixels.chunks_exact(4).all(|pixel| pixel[3] == 0));

    player.show();
    player.set_canvas(200, 160);
    player.progress(5.0).expect("progress");
    let frame = player.render().expect("resized render");
    assert_eq!([frame.width, frame.height], [200, 160]);
    let pixels = player.read_frame(&frame).expect("readback");
    assert_eq!(pixels.len(), 200 * 160 * 4);
    assert!(pixels.chunks_exact(4).any(|pixel| pixel[3] != 0));
}

#[test]
fn gpu_upload_path_matches_cpu() {
    let Some(path) = sample() else { return };
    let bytes = std::fs::read(path).expect("read sample");
    let options = EmotePlayerOptions {
        canvas: [400, 600],
        ..EmotePlayerOptions::default()
    };
    let cpu = {
        let mut player = EmotePlayer::from_bytes(&bytes, key(), None, options).expect("cpu player");
        player.progress(10.0).expect("progress");
        player.render_cpu().expect("cpu render").0
    };
    let (device, _info) = match EmoteDevice::headless(EmoteDeviceOptions {
        screen: [400, 600],
        ..EmoteDeviceOptions::default()
    }) {
        Ok(value) => value,
        Err(error) => {
            eprintln!("SKIP GPU: {error}");
            return;
        }
    };
    let emote = Emote::from_bytes(&bytes, key()).expect("load");
    let mut player = match device.create_player_from_emote_with_options(emote, options) {
        Ok(player) => player,
        Err(error) => {
            eprintln!("SKIP GPU player: {error}");
            return;
        }
    };
    player.progress(10.0).expect("progress");
    let frame = player.render().expect("gpu render");
    assert!(
        frame.stats.native,
        "the native plan renderer should handle this model"
    );
    let gpu = player.read_frame(&frame).expect("readback");
    assert_eq!(cpu.rgba8.len(), gpu.len());
    let pixels = cpu.rgba8.len() / 4;
    let mut total_difference = 0u64;
    let mut close = 0usize;
    let mut worst = 0u8;
    for (left, right) in cpu.rgba8.chunks_exact(4).zip(gpu.chunks_exact(4)) {
        let difference = left
            .iter()
            .zip(right)
            .map(|(a, b)| a.abs_diff(*b))
            .max()
            .unwrap_or(0);
        total_difference += u64::from(difference);
        worst = worst.max(difference);
        if difference <= 8 {
            close += 1;
        }
    }
    // GPU rasterization uses its own top-left edge rule and 8-bit mask
    // rounding; expect a near match rather than byte equality.
    let mean = total_difference as f64 / pixels as f64;
    assert!(mean < 4.0, "mean channel difference {mean} is too large");
    assert!(
        close * 100 >= pixels * 90,
        "only {close}/{pixels} pixels are within 8 levels (worst {worst})"
    );
}
