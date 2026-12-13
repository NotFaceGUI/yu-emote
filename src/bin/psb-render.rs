//! Render one E-mote frame with the Serica CPU compositor.
//!
//! ```text
//! psb-render <model.psb> [--key HEX] [--timeline NAME] [--time TICKS]
//!            [--seconds S] [--loop] [--var NAME=VALUE]...
//!            [--view SCALE,X,Y] [--canvas WxH] [--out FILE.png]
//! ```

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::fs::File;
use std::io::BufWriter;
use std::process::ExitCode;

use serde_json::json;
use yu_emote::{EMOTE_TICKS_PER_SECOND, Emote, TimelinePlayMode};

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::FAILURE
        }
    }
}

fn parse_key(raw: &str) -> Result<u32, String> {
    let trimmed = raw.trim();
    if let Some(hex) = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        u32::from_str_radix(hex, 16).map_err(|_| format!("invalid key `{raw}`"))
    } else {
        trimmed.parse().map_err(|_| format!("invalid key `{raw}`"))
    }
}

fn write_png(
    path: &str,
    width: u32,
    height: u32,
    rgba: &[u8],
) -> Result<(), Box<dyn std::error::Error>> {
    let file = File::create(path)?;
    let mut encoder = png::Encoder::new(BufWriter::new(file), width, height);
    encoder.set_color(png::ColorType::Rgba);
    encoder.set_depth(png::BitDepth::Eight);
    let mut writer = encoder.write_header()?;
    writer.write_image_data(rgba)?;
    Ok(())
}

fn run() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args().skip(1);
    let Some(path) = args.next() else {
        eprintln!(
            "usage: psb-render <model.psb> [--key HEX] [--timeline NAME] [--time TICKS] \
             [--seconds S] [--loop] [--var NAME=VALUE]... [--view SCALE,X,Y] \
             [--canvas WxH] [--out FILE.png]"
        );
        return Ok(());
    };
    let mut key = None;
    let mut timeline = None;
    let mut tick_count = 0.0f32;
    let mut seconds = 0.0f32;
    let mut looping = false;
    let mut variables = BTreeMap::new();
    let mut view = None;
    let mut canvas = [900u32, 1400u32];
    let mut output = None;
    while let Some(arg) = args.next() {
        let mut next = |name: &str| -> Result<String, String> {
            args.next().ok_or_else(|| format!("{name} needs a value"))
        };
        match arg.as_str() {
            "--key" => key = Some(parse_key(&next("--key")?)?),
            "--timeline" => timeline = Some(next("--timeline")?),
            "--time" => tick_count = next("--time")?.parse()?,
            "--seconds" => seconds = next("--seconds")?.parse()?,
            "--loop" => looping = true,
            "--var" => {
                let spec = next("--var")?;
                let (name, value) = spec
                    .split_once('=')
                    .ok_or_else(|| format!("invalid --var `{spec}`"))?;
                variables.insert(name.to_owned(), value.parse::<f64>()?);
            }
            "--view" => {
                let spec = next("--view")?;
                let parts: Vec<_> = spec.split(',').collect();
                if parts.len() != 3 {
                    return Err(format!("--view needs SCALE,X,Y, got `{spec}`").into());
                }
                view = Some([
                    parts[0].parse::<f32>()?,
                    parts[1].parse::<f32>()?,
                    parts[2].parse::<f32>()?,
                ]);
            }
            "--canvas" => {
                let spec = next("--canvas")?;
                let (width, height) = spec
                    .split_once(['x', 'X', ','])
                    .ok_or_else(|| format!("--canvas needs WxH, got `{spec}`"))?;
                canvas = [width.parse::<u32>()?.max(1), height.parse::<u32>()?.max(1)];
            }
            "--out" => output = Some(next("--out")?),
            other => return Err(format!("unknown argument `{other}`").into()),
        }
    }

    let mut emote = Emote::load(&path, key)?;
    emote.set_variables(&variables)?;
    let total_ticks = tick_count + seconds * EMOTE_TICKS_PER_SECOND;
    if let Some(name) = timeline.as_deref() {
        let mode = if looping {
            TimelinePlayMode::LOOP
        } else {
            TimelinePlayMode::ONCE
        };
        emote.play_timeline_mode(name, mode)?;
    }
    emote.advance_ticks(total_ticks)?;

    let origin = emote.origin();
    if let Some([scale, x, y]) = view {
        let player = emote.player_mut();
        player.set_scale(scale, 0.0, 0.0);
        player.set_rot(0.0, 0.0, 0.0);
        player.set_coord(
            x + origin[0] - canvas[0] as f32 * 0.5,
            y + origin[1] - canvas[1] as f32 * 0.5,
            0.0,
            0.0,
        );
    }

    let frame = emote.render_cpu(canvas)?;
    let bbox = yu_emote::soft::RenderImage {
        width: frame.width,
        height: frame.height,
        rgba8: frame.pixels.clone(),
    }
    .coverage_bbox();
    if let Some(path) = output {
        write_png(&path, frame.width, frame.height, &frame.pixels)?;
    }
    let mut summary = String::new();
    writeln!(
        summary,
        "{}",
        serde_json::to_string_pretty(&json!({
            "timeline": timeline,
            "ticks": total_ticks,
            "canvas": [frame.width, frame.height],
            "covered": frame.visible_pixels(),
            "bbox": bbox,
            "timelines": emote.timeline_names().len(),
            "variables": emote.variables().len(),
        }))?
    )?;
    print!("{summary}");
    Ok(())
}
