//! `EMOTE` protocol parsing and multi-player stage behavior.

use std::path::PathBuf;

use yu_emote::{
    EmoteAction, EmoteArg, EmoteDevice, EmoteDeviceOptions, EmoteInfoRequest, EmoteRequest,
    EmoteStage, TARGET_FORMAT,
};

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
fn parses_variable_request() {
    let request = EmoteRequest::parse([
        ("ID", EmoteArg::from("CH_1")),
        ("VAR", EmoteArg::from("face_talk")),
        ("VAR2", EmoteArg::Float(2.5)),
        ("VARNUM", EmoteArg::Int(1)),
        ("TIME", EmoteArg::Int(500)),
    ])
    .expect("parse");
    assert_eq!(request.id.as_deref(), Some("CH_1"));
    assert_eq!(
        request.actions,
        vec![EmoteAction::Variable {
            name: "face_talk".to_string(),
            value: 2.5,
            fade_ms: 500.0,
        }]
    );
    assert!(request.ignored.is_empty());
}

#[test]
fn parses_additive_play_and_fade_stop() {
    let play = EmoteRequest::parse([
        ("ID", EmoteArg::from("CH_1")),
        ("LABEL", EmoteArg::from("sample_00")),
        ("PLAY", EmoteArg::Int(2)),
        ("TIME", EmoteArg::Int(1000)),
        ("RATIO", EmoteArg::Int(50)),
    ])
    .expect("parse play");
    assert_eq!(
        play.actions,
        vec![EmoteAction::Play {
            label: "sample_00".to_string(),
            difference: true,
            fade_ms: 1000.0,
            ratio: Some(0.5),
        }]
    );

    let stop = EmoteRequest::parse([
        ("ID", EmoteArg::from("CH_1")),
        ("LABEL", EmoteArg::from("sample_00")),
        ("STOP", EmoteArg::Int(2)),
        ("TIME", EmoteArg::Int(300)),
    ])
    .expect("parse stop");
    assert_eq!(
        stop.actions,
        vec![EmoteAction::Stop {
            label: "sample_00".to_string(),
            fade_ms: 300.0,
        }]
    );
}

#[test]
fn parses_global_tuning_without_id() {
    let request = EmoteRequest::parse([
        ("HAIR", EmoteArg::Int(128)),
        ("BUST", EmoteArg::Int(64)),
        ("PARTS", EmoteArg::Int(32)),
        ("SMOOTH", EmoteArg::Int(1)),
    ])
    .expect("parse config");
    assert!(request.id.is_none());
    assert!(request.actions.is_empty());
    assert_eq!(request.config.hair, Some(128.0));
    assert_eq!(request.config.bust, Some(64.0));
    assert_eq!(request.config.parts, Some(32.0));
    assert_eq!(request.config.smooth, Some(1.0));
}

#[test]
fn parses_info_queries_and_ignores_write_target() {
    let request = EmoteInfoRequest::parse([
        ("ID", EmoteArg::from("CH_1")),
        ("ANIMATION", EmoteArg::Int(1)),
        ("LET", EmoteArg::from("result")),
    ])
    .expect("parse info");
    assert_eq!(request.id.as_deref(), Some("CH_1"));
    assert!(request.animation);
    assert!(request.label.is_none());
    assert!(request.ignored.is_empty());
}

#[test]
fn unknown_arguments_are_reported() {
    let request = EmoteRequest::parse([
        ("ID", EmoteArg::from("CH_1")),
        ("MYSTERY", EmoteArg::Int(7)),
    ])
    .expect("parse");
    assert_eq!(request.ignored, vec!["MYSTERY".to_string()]);
}

#[test]
fn stage_loads_applies_advances_and_renders() {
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
    let mut stage = EmoteStage::new(device);
    stage.set_key(key());
    let size = stage.load("CH_1", &bytes).expect("load");
    assert!(size[0] > 0 && size[1] > 0);

    let label = stage
        .player("CH_1")
        .and_then(|player| player.main_timeline_label_at(0))
        .or_else(|| {
            stage
                .player("CH_1")
                .and_then(|player| player.emote().timeline_names().first().cloned())
        })
        .expect("model has a timeline");
    let request = EmoteRequest::parse([
        ("ID", EmoteArg::from("CH_1")),
        ("LABEL", EmoteArg::from(label.as_str())),
        ("PLAY", EmoteArg::Int(1)),
    ])
    .expect("parse play");
    stage.apply(&request).expect("apply play");
    stage.advance(16.0).expect("advance");

    let target = stage
        .device()
        .device()
        .create_texture(&wgpu::TextureDescriptor {
            label: Some("yu-emote stage target"),
            size: wgpu::Extent3d {
                width: size[0],
                height: size[1],
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: TARGET_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT
                .union(wgpu::TextureUsages::TEXTURE_BINDING)
                .union(wgpu::TextureUsages::COPY_SRC),
            view_formats: &[],
        });
    stage.render("CH_1", &target).expect("render");
    let pixels = stage
        .player("CH_1")
        .expect("player")
        .read_texture(&target, size[0], size[1])
        .expect("readback");
    assert_eq!(pixels.len(), size[0] as usize * size[1] as usize * 4);
    assert!(
        pixels.chunks_exact(4).any(|pixel| pixel[3] != 0),
        "the character should produce visible pixels"
    );
    assert_eq!(pixels[3], 0, "the layer clear must be transparent");

    let unknown = EmoteRequest::parse([
        ("ID", EmoteArg::from("missing")),
        ("SKIP", EmoteArg::Int(1)),
    ])
    .expect("parse unknown");
    assert!(stage.apply(&unknown).is_err());
}
