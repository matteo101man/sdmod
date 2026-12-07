//! sdanim: animation tools for sdmod (standalone binary so it builds without touching
//! sdpack's main.rs; the same modules can be wired into `sdpack` as subcommands).
//!
//!   sdanim info <clip name> [--game <dir>]          dump a stock AnimationResource byte-level
//!   sdanim banks <clip name> [--game <dir>]         which .abk banks list the clip
//!   sdanim anim-retarget ...                        see src/anim_retarget.rs
//!   sdanim object-clips ...                         see src/anim_retarget.rs
//!   sdanim roundtrip <clip name> [--game <dir>]      decode a stock clip, re-encode, compare

#[path = "../anim_res.rs"]
mod anim_res;
#[path = "../anim_write.rs"]
mod anim_write;
#[path = "../anim_mirror.rs"]
mod anim_mirror;
#[path = "../anim_retarget.rs"]
mod anim_retarget;
#[path = "../bigwrite.rs"]
#[allow(dead_code)]
mod bigwrite;
#[path = "../stockres.rs"]
#[allow(dead_code)]
mod stockres;

use std::process::ExitCode;

const DEFAULT_GAME: &str = r"D:\Games\Sleeping Dogs Definitive Edition";

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let rest = args.get(1..).unwrap_or(&[]).to_vec();
    let r = match args.first().map(String::as_str) {
        Some("info") => anim_res::cmd_info(&rest, DEFAULT_GAME),
        Some("banks") => anim_res::cmd_banks(&rest, DEFAULT_GAME),
        Some("bankrefs") => anim_res::cmd_bankrefs(&rest, DEFAULT_GAME),
        Some("rawpf") => anim_res::cmd_rawpf(&rest, DEFAULT_GAME),
        Some("survey") => anim_res::cmd_survey(&rest, DEFAULT_GAME),
        Some("roundtrip") => anim_res::cmd_roundtrip(&rest, DEFAULT_GAME),
        Some("anim-retarget") => anim_retarget::cmd(&rest, DEFAULT_GAME),
        Some("anim-mirror") => anim_mirror::cmd(&rest, DEFAULT_GAME),
        Some("object-clips") => anim_retarget::cmd_object(&rest, DEFAULT_GAME),
        _ => Err("usage: sdanim info|banks|roundtrip|anim-retarget|object-clips ...".into()),
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("error: {e}");
            ExitCode::FAILURE
        }
    }
}
