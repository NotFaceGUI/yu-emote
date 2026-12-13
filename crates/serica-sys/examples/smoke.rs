// SPDX-License-Identifier: GPL-3.0-or-later
//! Load a PSB through the Serica bridge and print metadata.
//!
//! ```text
//! SERICA_PSB=model.psb [SERICA_SEED=0x...] cargo run -p serica-sys --example smoke
//! ```

use std::env;
use std::fs;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = env::var("SERICA_PSB")
        .or_else(|_| env::args().nth(1).ok_or(std::env::VarError::NotPresent))?;
    let seed = env::var("SERICA_SEED")
        .ok()
        .or_else(|| env::args().nth(2))
        .and_then(|text| serica_sys::parse_seed(&text));
    let bytes = fs::read(&path)?;
    let model = serica_sys::Model::load(&bytes, seed, true)?;
    let screen = model.screen();
    println!(
        "screen={}x{} origin=({},{}) clear={:02x?} base={}/{}",
        screen.width,
        screen.height,
        screen.origin_x,
        screen.origin_y,
        model.clear_color(),
        model.base_chara(),
        model.base_motion()
    );
    println!(
        "timelines={} atlases={}",
        model.timeline_count(),
        model.atlas_count()
    );
    for index in 0..model.timeline_count().min(12) {
        if let Some(timeline) = model.timeline(index) {
            println!(
                "  [{}] {} last={} loop={}..{} diff={}",
                index,
                timeline.label,
                timeline.last_time,
                timeline.loop_begin,
                timeline.loop_end,
                timeline.diff
            );
        }
    }
    for index in 0..model.atlas_count() {
        let (width, height) = model.atlas_size(index).unwrap_or((0, 0));
        println!(
            "  atlas {} {}x{} rgba={}",
            model.atlas_name(index).unwrap_or_default(),
            width,
            height,
            model
                .atlas_rgba(index)
                .map(|pixels| pixels.len())
                .unwrap_or(0)
        );
    }
    Ok(())
}
