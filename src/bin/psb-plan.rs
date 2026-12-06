//! `psb-plan`: inspect the native Serica frame plan without rendering it.
//!
//! ```text
//! psb-plan <model.psb> [--key HEX] [--canvas WxH] [--timeline NAME]
//!          [--ticks N] [--meshes N]
//! ```

use std::collections::BTreeMap;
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
        eprintln!(
            "usage: psb-plan <model.psb> [--key HEX] [--canvas WxH] [--timeline NAME] \
             [--ticks N] [--meshes N]"
        );
        return Ok(());
    };
    let mut key = None;
    let mut canvas = [800u32, 1080u32];
    let mut timeline = None;
    let mut ticks = 30.0f32;
    let mut mesh_limit = 12usize;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--key" => key = Some(parse_key(&args.next().ok_or("--key needs a value")?)?),
            "--canvas" => {
                let spec = args.next().ok_or("--canvas needs WxH")?;
                let (width, height) = spec.split_once('x').ok_or("--canvas needs WxH")?;
                canvas = [width.parse::<u32>()?.max(1), height.parse::<u32>()?.max(1)];
            }
            "--timeline" => timeline = Some(args.next().ok_or("--timeline needs a value")?),
            "--ticks" => ticks = args.next().ok_or("--ticks needs a value")?.parse()?,
            "--meshes" => mesh_limit = args.next().ok_or("--meshes needs a value")?.parse()?,
            other => return Err(format!("unknown argument `{other}`").into()),
        }
    }

    let bytes = std::fs::read(&path)?;
    let mut emote = Emote::from_bytes(&bytes, key)?;
    let label = timeline.or_else(|| emote.timeline_names().first().cloned());
    if let Some(label) = label.as_deref() {
        let looping = emote.is_loop_timeline(label);
        emote.play_timeline(label, looping)?;
    }
    emote.set_canvas(canvas);
    emote.advance_ticks(ticks.max(0.0))?;

    let plan = emote.player().prepare_plan(canvas[0], canvas[1])?;
    let mut modes = BTreeMap::<u32, usize>::new();
    let mut max_clips = 0usize;
    let mut spatial_meshes = 0usize;
    let mut spatial_passes = 0usize;
    let mut vertex_total = 0usize;
    let mut colored_meshes = 0usize;
    let mut mesh_samples = Vec::new();
    for index in 0..plan.mesh_count() {
        let Some(mesh) = plan.mesh(index) else {
            continue;
        };
        *modes.entry(mesh.blend_mode).or_default() += 1;
        max_clips = max_clips.max(mesh.clips.len());
        spatial_meshes += usize::from(!mesh.spatial.is_empty());
        spatial_passes += mesh.spatial.len();
        vertex_total += mesh.vertices.len();
        colored_meshes += usize::from(!mesh.colors.is_empty());
        if mesh_samples.len() < mesh_limit {
            mesh_samples.push(json!({
                "index": index,
                "atlas": mesh.atlas,
                "rect": [mesh.left, mesh.top, mesh.width, mesh.height],
                "grid": mesh.grid,
                "blend_mode": mesh.blend_mode,
                "gain": mesh.gain,
                "grayscale": mesh.grayscale,
                "opacity": mesh.opacity,
                "clips": mesh.clips,
                "vertices": mesh.vertices.len(),
                "colors": mesh.colors.len(),
                "spatial": mesh.spatial.len(),
            }));
        }
    }
    let mut op_kinds = BTreeMap::<String, usize>::new();
    for index in 0..plan.op_count() {
        if let Some(op) = plan.op(index) {
            *op_kinds.entry(format!("{:?}", op.kind)).or_default() += 1;
        }
    }
    let atlases: Vec<_> = (0..plan.atlas_count())
        .filter_map(|index| plan.atlas(index))
        .enumerate()
        .map(|(index, atlas)| {
            json!({
                "index": index,
                "width": atlas.width,
                "height": atlas.height,
            })
        })
        .collect();
    println!(
        "{}",
        serde_json::to_string_pretty(&json!({
            "canvas": [plan.width(), plan.height()],
            "mask_count": plan.mask_count(),
            "clear": plan.clear_rgba(),
            "smoothing": plan.smoothing(),
            "atlases": atlases,
            "meshes": plan.mesh_count(),
            "ops": plan.op_count(),
            "op_kinds": op_kinds,
            "blend_modes": modes,
            "max_clips": max_clips,
            "spatial_meshes": spatial_meshes,
            "spatial_passes": spatial_passes,
            "vertex_total": vertex_total,
            "colored_meshes": colored_meshes,
            "samples": mesh_samples,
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
