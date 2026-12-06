//! Drive one E-mote model through the Serica player facade.
//!
//! `--gpu` renders Serica's native frame plan on a headless wgpu device; the
//! JSON `stats.native` field reports whether the native path ran.
//!
//! ```text
//! psb-player <model.psb> [--key HEX] [--timeline NAME] [--ticks N]
//!            [--canvas WxH] [--view SCALE,X,Y] [--gpu] [--out FILE.png]
//! ```

use std::fs::File;
use std::io::BufWriter;
use std::process::ExitCode;

use serde_json::json;
use yu_emote::Emote;
use yu_emote::player::{EmoteDevice, EmoteDeviceOptions, EmotePlayer, EmotePlayerOptions};
use yu_emote::soft::ViewTransform;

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
            "usage: psb-player <model.psb> [--key HEX] [--timeline NAME] [--ticks N] \
             [--canvas WxH] [--view SCALE,X,Y] [--gpu] [--out FILE.png]"
        );
        return Ok(());
    };
    let mut key = None;
    let mut timeline = None;
    let mut ticks = 0.0f32;
    let mut canvas = [800u32, 1080u32];
    let mut view = None;
    let mut gpu = false;
    let mut output = None;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--key" => {
                let value = args.next().ok_or("--key needs a value")?;
                key = Some(parse_key(&value)?);
            }
            "--timeline" => timeline = Some(args.next().ok_or("--timeline needs a value")?),
            "--ticks" => ticks = args.next().ok_or("--ticks needs a value")?.parse()?,
            "--canvas" => {
                let spec = args.next().ok_or("--canvas needs WxH")?;
                let (width, height) = spec.split_once('x').ok_or("--canvas needs WxH")?;
                canvas = [width.parse::<u32>()?.max(1), height.parse::<u32>()?.max(1)];
            }
            "--view" => {
                let spec = args.next().ok_or("--view needs SCALE,X,Y")?;
                let parts: Vec<_> = spec.split(',').collect();
                if parts.len() != 3 {
                    return Err(format!("--view needs SCALE,X,Y, got `{spec}`").into());
                }
                view = Some(ViewTransform {
                    scale: parts[0].parse()?,
                    rotation: 0.0,
                    offset: [parts[1].parse()?, parts[2].parse()?],
                });
            }
            "--gpu" => gpu = true,
            "--out" => output = Some(args.next().ok_or("--out needs a value")?),
            other => return Err(format!("unknown argument `{other}`").into()),
        }
    }

    let bytes = std::fs::read(&path)?;
    let options = EmotePlayerOptions {
        canvas,
        view,
        margin: 20.0,
    };
    let mut player = if gpu {
        let (device, _info) = EmoteDevice::headless(EmoteDeviceOptions {
            screen: canvas,
            ..EmoteDeviceOptions::default()
        })?;
        let emote = Emote::from_bytes(&bytes, key)?;
        device.create_player_from_emote_with_options(emote, options)?
    } else {
        EmotePlayer::from_bytes(&bytes, key, None, options)?
    };
    if let Some(name) = timeline.as_deref() {
        player.play_timeline_looping(name, false)?;
    }
    let mut remaining = ticks;
    while remaining >= 1.0 {
        player.progress(1.0)?;
        remaining -= 1.0;
    }
    if remaining > 0.0 {
        player.progress(remaining)?;
    }
    let (width, height, pixels, stats) = if gpu {
        let frame = player.render()?;
        let pixels = player.read_frame(&frame)?;
        (frame.width, frame.height, pixels, json!(frame.stats))
    } else {
        let (image, stats) = player.render_cpu()?;
        (image.width, image.height, image.rgba8, json!(stats))
    };
    if let Some(path) = output {
        write_png(&path, width, height, &pixels)?;
    }
    let covered = pixels.chunks_exact(4).filter(|pixel| pixel[3] != 0).count();
    println!(
        "{}",
        serde_json::to_string_pretty(&json!({
            "gpu": gpu,
            "timeline": timeline,
            "ticks": ticks,
            "canvas": [width, height],
            "covered": covered,
            "stats": stats,
            "variables": player.variable_count(),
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
