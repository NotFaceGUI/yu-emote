//! `psb-key-search`: recover the single 32-bit body key of an encrypted PSB.
//!
//! ```text
//! psb-key-search <model.psb> [threads] [--start HEX] [--end HEX]
//! ```
//!
//! The recovered key is a per-game value. It is never hard-coded or written
//! into the repository; pass it to `--key`/`YURIS_EMOTE_KEY`.

use std::process::ExitCode;

use yu_emote::key_search::{KeySearchOptions, is_encrypted, search_emote_key};

fn need(args: &mut impl Iterator<Item = String>, option: &str) -> Result<String, String> {
    args.next().ok_or_else(|| format!("{option} needs a value"))
}

fn parse_key(raw: &str) -> Result<u32, String> {
    let trimmed = raw.trim();
    if let Some(hex) = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        u32::from_str_radix(hex, 16).map_err(|_| format!("invalid key `{raw}`"))
    } else {
        trimmed
            .parse::<u32>()
            .map_err(|_| format!("invalid key `{raw}`"))
    }
}

fn run() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args().skip(1);
    let Some(path) = args.next() else {
        eprintln!("usage: psb-key-search <model.psb> [threads] [--start HEX] [--end HEX]");
        return Ok(());
    };
    let mut options = KeySearchOptions::default();
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--start" => options.start_key = parse_key(&need(&mut args, "--start")?)?,
            "--end" => options.end_key = parse_key(&need(&mut args, "--end")?)?,
            other => {
                options.threads = other
                    .parse()
                    .map_err(|_| format!("invalid thread count `{other}`"))?;
            }
        }
    }

    let data = std::fs::read(&path)?;
    if data.starts_with(b"mdf") {
        return Err("MDF-wrapped PSB: extract the inner PSB before searching".into());
    }
    if !data.starts_with(b"PSB\0") {
        return Err("not a PSB file (bad signature)".into());
    }
    if !is_encrypted(&data) {
        println!("file is not encrypted; no key is required");
        return Ok(());
    }
    let started = std::time::Instant::now();
    match search_emote_key(&data, options)? {
        Some(result) => {
            println!(
                "key=0x{:08X} tested={} elapsed_ms={}",
                result.key,
                result.tested_keys,
                started.elapsed().as_millis()
            );
            Ok(())
        }
        None => Err(format!(
            "no key found in range 0x{:08X}..=0x{:08X}",
            options.start_key, options.end_key
        )
        .into()),
    }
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
