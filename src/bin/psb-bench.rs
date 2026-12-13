//! `psb-bench`: frame-time benchmark for the CPU compositor and the host
//! upload path.
//!
//! ```text
//! psb-bench <model.psb> [--key HEX] [--canvas WxH] [--frames N]
//!           [--timeline NAME] [--gpu] [--readback]
//! ```

use std::process::ExitCode;
use std::time::{Duration, Instant};

use serde_json::json;
use yu_emote::Emote;
use yu_emote::player::{EmoteDevice, EmoteDeviceOptions, EmotePlayer, EmotePlayerOptions};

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

struct Timings {
    samples: Vec<f64>,
}

impl Timings {
    fn new(capacity: usize) -> Self {
        Self {
            samples: Vec::with_capacity(capacity),
        }
    }

    fn push(&mut self, elapsed: Duration) {
        self.samples.push(elapsed.as_secs_f64() * 1000.0);
    }

    fn summary(&self) -> serde_json::Value {
        let mut sorted = self.samples.clone();
        sorted.sort_by(f64::total_cmp);
        let mean = if sorted.is_empty() {
            0.0
        } else {
            sorted.iter().sum::<f64>() / sorted.len() as f64
        };
        json!({
            "frames": sorted.len(),
            "mean_ms": mean,
            "min_ms": sorted.first().copied().unwrap_or(0.0),
            "p50_ms": sorted.get(sorted.len() / 2).copied().unwrap_or(0.0),
            "max_ms": sorted.last().copied().unwrap_or(0.0),
            "fps": if mean > 0.0 { 1000.0 / mean } else { 0.0 },
        })
    }
}

fn play_first(player: &mut EmotePlayer, timeline: Option<&str>) {
    let label = timeline
        .map(str::to_owned)
        .or_else(|| player.main_timeline_label_at(0));
    if let Some(label) = label {
        let _ = player.play_timeline_looping(&label, true);
    }
}

fn bench_cpu(
    bytes: &[u8],
    key: Option<u32>,
    canvas: [u32; 2],
    frames: usize,
    timeline: Option<&str>,
) -> Result<(serde_json::Value, usize), Box<dyn std::error::Error>> {
    let mut player = EmotePlayer::from_bytes(
        bytes,
        key,
        None,
        EmotePlayerOptions {
            canvas,
            ..EmotePlayerOptions::default()
        },
    )?;
    play_first(&mut player, timeline);
    for _ in 0..5 {
        player.progress(1.0)?;
        player.render_cpu()?;
    }
    let mut full = Timings::new(frames);
    let mut render = Timings::new(frames);
    let mut covered = 0;
    for _ in 0..frames {
        let start = Instant::now();
        player.progress(1.0)?;
        let render_start = Instant::now();
        let (image, _stats) = player.render_cpu()?;
        render.push(render_start.elapsed());
        full.push(start.elapsed());
        covered = image.rgba8.chunks_exact(4).filter(|p| p[3] != 0).count();
    }
    Ok((
        json!({
            "full_frame": full.summary(),
            "render_only": render.summary(),
            "covered": covered,
        }),
        covered,
    ))
}

fn bench_gpu(
    bytes: &[u8],
    key: Option<u32>,
    canvas: [u32; 2],
    frames: usize,
    timeline: Option<&str>,
    readback: bool,
) -> Result<serde_json::Value, Box<dyn std::error::Error>> {
    let (device, info) = EmoteDevice::headless(EmoteDeviceOptions {
        screen: canvas,
        ..EmoteDeviceOptions::default()
    })?;
    let emote = Emote::from_bytes(bytes, key)?;
    let mut player = device.create_player_from_emote_with_options(
        emote,
        EmotePlayerOptions {
            canvas,
            ..EmotePlayerOptions::default()
        },
    )?;
    play_first(&mut player, timeline);
    for _ in 0..5 {
        player.progress(1.0)?;
        let _ = player.render()?;
    }
    let mut full = Timings::new(frames);
    let mut progress = Timings::new(frames);
    let mut read = Timings::new(frames);
    let mut last_stats = None;
    for _ in 0..frames {
        let start = Instant::now();
        let progress_start = Instant::now();
        player.progress(1.0)?;
        progress.push(progress_start.elapsed());
        let frame = player.render()?;
        last_stats = Some(frame.stats);
        full.push(start.elapsed());
        if readback {
            let read_start = Instant::now();
            let _ = player.read_frame(&frame)?;
            read.push(read_start.elapsed());
        }
    }
    let mut plan_only = Timings::new(frames);
    for _ in 0..frames {
        player.progress(1.0)?;
        let start = Instant::now();
        let plan = player.emote().player().prepare_plan(canvas[0], canvas[1])?;
        std::hint::black_box(plan.mesh_count());
        plan_only.push(start.elapsed());
    }
    Ok(json!({
        "adapter": info.name,
        "backend": format!("{:?}", info.backend),
        "upload_frame": full.summary(),
        "progress": progress.summary(),
        "stats": last_stats,
        "readback": readback.then(|| read.summary()),
        "plan_only": plan_only.summary(),
    }))
}

fn run() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args().skip(1);
    let Some(path) = args.next() else {
        eprintln!(
            "usage: psb-bench <model.psb> [--key HEX] [--canvas WxH] [--frames N] \
             [--timeline NAME] [--gpu] [--readback]"
        );
        return Ok(());
    };
    let mut key = None;
    let mut canvas = [800u32, 1080u32];
    let mut frames = 120usize;
    let mut timeline = None;
    let mut gpu = false;
    let mut readback = false;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--key" => key = Some(parse_key(&args.next().ok_or("--key needs a value")?)?),
            "--canvas" => {
                let spec = args.next().ok_or("--canvas needs WxH")?;
                let (width, height) = spec.split_once('x').ok_or("--canvas needs WxH")?;
                canvas = [width.parse::<u32>()?.max(1), height.parse::<u32>()?.max(1)];
            }
            "--frames" => frames = args.next().ok_or("--frames needs a value")?.parse()?,
            "--timeline" => timeline = Some(args.next().ok_or("--timeline needs a value")?),
            "--gpu" => gpu = true,
            "--readback" => readback = true,
            other => return Err(format!("unknown argument `{other}`").into()),
        }
    }
    if frames == 0 {
        return Err("--frames must be positive".into());
    }

    let bytes = std::fs::read(&path)?;
    let load_start = Instant::now();
    let (cpu, covered) = bench_cpu(&bytes, key, canvas, frames, timeline.as_deref())?;
    let cpu_total = load_start.elapsed();
    let gpu = if gpu {
        let start = Instant::now();
        let value = bench_gpu(&bytes, key, canvas, frames, timeline.as_deref(), readback)?;
        Some((value, start.elapsed()))
    } else {
        None
    };

    println!(
        "{}",
        serde_json::to_string_pretty(&json!({
            "canvas": canvas,
            "frames": frames,
            "covered": covered,
            "cpu": cpu,
            "cpu_wall_ms": cpu_total.as_secs_f64() * 1000.0,
            "gpu": gpu.as_ref().map(|(value, _)| value),
            "gpu_wall_ms": gpu.as_ref().map(|(_, wall)| wall.as_secs_f64() * 1000.0),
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
