//! Render a PSB through the new Serica runtime.
//!
//! `SERICA_PSB=model.psb [SERICA_SEED=0x..] [SERICA_OUT=frame.png] cargo run --release --example serica_cpu`

use std::env;
use std::fs;
use yu_emote::SericaEmote;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = env::var("SERICA_PSB")?;
    let seed = env::var("SERICA_SEED")
        .ok()
        .and_then(|text| serica_sys::parse_seed(&text));
    let bytes = fs::read(path)?;
    let mut emote = SericaEmote::from_bytes(&bytes, seed)?;
    if let Some(timeline) = emote.timelines().first().cloned() {
        emote.play_timeline(&timeline.label, false)?;
    }
    for _ in 0..30 {
        emote.advance_ticks(1.0)?;
    }
    let canvas = emote.screen_size();
    let frame = emote.render_cpu([canvas[0] as u32, canvas[1] as u32])?;
    println!(
        "screen={:?} timelines={} variables={} frame={}x{} visible={} checksum={:016x}",
        canvas,
        emote.timeline_names().len(),
        emote.variables().len(),
        frame.width,
        frame.height,
        frame.visible_pixels(),
        frame
            .pixels
            .iter()
            .fold(0u64, |sum, value| sum.wrapping_add(u64::from(*value)))
    );
    if let Ok(out) = env::var("SERICA_OUT") {
        let file = fs::File::create(&out)?;
        let mut encoder =
            png::Encoder::new(std::io::BufWriter::new(file), frame.width, frame.height);
        encoder.set_color(png::ColorType::Rgba);
        encoder.set_depth(png::BitDepth::Eight);
        let mut writer = encoder.write_header()?;
        writer.write_image_data(&frame.pixels)?;
        println!("wrote {out}");
    }
    Ok(())
}
