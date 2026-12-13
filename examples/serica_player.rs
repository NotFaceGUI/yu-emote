//! Render a PSB through the new kernel-facing Serica player facade.
//!
//! `SERICA_PSB=model.psb [SERICA_SEED=0x..] [SERICA_OUT=frame.png] \
//!  cargo run --release --example serica_player`

use std::env;
use std::fs;
use yu_emote::Emote;
use yu_emote::player::{EmoteDevice, EmoteDeviceOptions, EmotePlayerOptions};
use yu_emote::soft::ViewTransform;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = env::var("SERICA_PSB")?;
    let seed = env::var("SERICA_SEED")
        .ok()
        .and_then(|text| serica_sys::parse_seed(&text));
    let bytes = fs::read(path)?;
    let (device, info) = EmoteDevice::headless(EmoteDeviceOptions {
        screen: [800, 1080],
        ..EmoteDeviceOptions::default()
    })?;
    let options = EmotePlayerOptions {
        canvas: [800, 1080],
        view: Some(ViewTransform {
            scale: 0.55,
            rotation: 0.0,
            offset: [400.0, 540.0],
        }),
        margin: 20.0,
    };
    let emote = Emote::from_bytes(&bytes, seed)?;
    let mut player = device.create_player_from_emote_with_options(emote, options)?;
    if let Some(timeline) = player.main_timeline_label_at(0) {
        player.play_timeline_looping(&timeline, true)?;
    }
    for _ in 0..30 {
        player.progress(1.0)?;
    }
    let (cpu, stats) = player.render_cpu()?;
    let frame = player.render()?;
    let gpu = player.read_frame(&frame)?;
    let matching = cpu.rgba8 == gpu;
    let visible = cpu
        .rgba8
        .chunks_exact(4)
        .filter(|pixel| pixel[3] != 0)
        .count();
    println!(
        "adapter={:?} cpu={}x{} visible={} stats={:?} gpu_match={matching}",
        info.backend, cpu.width, cpu.height, visible, stats,
    );
    if let Ok(out) = env::var("SERICA_OUT") {
        let file = fs::File::create(&out)?;
        let mut encoder = png::Encoder::new(std::io::BufWriter::new(file), cpu.width, cpu.height);
        encoder.set_color(png::ColorType::Rgba);
        encoder.set_depth(png::BitDepth::Eight);
        let mut writer = encoder.write_header()?;
        writer.write_image_data(&cpu.rgba8)?;
        println!("wrote {out}");
    }
    Ok(())
}
