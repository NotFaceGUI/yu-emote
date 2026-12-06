//! `psb-info`: JSON summary of a Serica-loaded E-mote model.
//!
//! ```text
//! psb-info <model.psb> [--key HEX]
//! ```

use std::process::ExitCode;

use serde_json::json;
use yu_emote::Emote;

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

fn run() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args().skip(1);
    let Some(path) = args.next() else {
        eprintln!("usage: psb-info <model.psb> [--key HEX]");
        return Ok(());
    };
    let mut key = None;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--key" => {
                let value = args.next().ok_or("--key needs a value")?;
                key = Some(parse_key(&value)?);
            }
            other => return Err(format!("unknown argument `{other}`").into()),
        }
    }

    let emote = Emote::load(&path, key)?;
    let screen = emote.screen_size();
    let timelines: Vec<_> = emote
        .timelines()
        .into_iter()
        .map(|timeline| {
            json!({
                "name": timeline.label,
                "last_time": timeline.last_time,
                "loop": timeline.is_loop,
                "loop_begin": timeline.loop_begin,
                "loop_end": timeline.loop_end,
                "diff": timeline.diff,
            })
        })
        .collect();
    let textures: Vec<_> = emote
        .textures()?
        .into_iter()
        .map(|(index, texture)| {
            json!({
                "index": index,
                "name": emote.atlas_names().get(index as usize).cloned().unwrap_or_default(),
                "width": texture.width,
                "height": texture.height,
                "bytes": texture.rgba8.len(),
            })
        })
        .collect();
    let variables: Vec<_> = emote.variables().keys().cloned().collect();
    println!(
        "{}",
        serde_json::to_string_pretty(&json!({
            "screen_size": screen,
            "base_motion": emote.base_motion(),
            "base_chara": emote.base_chara(),
            "timelines": timelines,
            "variables": variables,
            "textures": textures,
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
