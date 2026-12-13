// SPDX-License-Identifier: GPL-3.0-or-later
//! Play the first timeline for N ticks and render a CPU frame.
//!
//! `SERICA_PSB=model.psb [SERICA_SEED=0x..] [SERICA_OUT=frame.png] cargo run -p serica-sys --example render`

use std::env;
use std::fs;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = env::var("SERICA_PSB")?;
    let seed = env::var("SERICA_SEED")
        .ok()
        .and_then(|text| serica_sys::parse_seed(&text));
    let bytes = fs::read(path)?;
    let model = serica_sys::Model::load(&bytes, seed, true)?;
    let mut player = serica_sys::Player::new(&model)?;
    player.show();

    let timeline = model
        .timeline(0)
        .map(|timeline| timeline.label)
        .unwrap_or_default();
    if !timeline.is_empty() {
        player.play_timeline(&timeline, 0)?;
    }
    for _ in 0..30 {
        player.progress(1.0);
    }
    let screen = model.screen();
    let width = if screen.width == 0 { 800 } else { screen.width };
    let height = if screen.height == 0 {
        1080
    } else {
        screen.height
    };
    let pixels = player.render_rgba(width, height)?;
    let visible = pixels.chunks_exact(4).filter(|pixel| pixel[3] != 0).count();
    let checksum = pixels
        .iter()
        .fold(0u64, |sum, value| sum.wrapping_add(u64::from(*value)));
    println!(
        "timeline={timeline:?} canvas={width}x{height} alpha_pixels={visible} checksum={checksum:016x}"
    );
    if let Ok(out) = env::var("SERICA_OUT") {
        let file = fs::File::create(&out)?;
        let mut encoder = png::Encoder::new(std::io::BufWriter::new(file), width, height);
        encoder.set_color(png::ColorType::Rgba);
        encoder.set_depth(png::BitDepth::Eight);
        let mut writer = encoder.write_header()?;
        writer.write_image_data(&pixels)?;
        println!("wrote {out}");
    }
    Ok(())
}
