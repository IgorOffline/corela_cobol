//! Corela output test, run with `cargo run` (not `cargo test`).
//! Runs `./build.sh && ./corela` in the repo root and checks stdout.
//! Prints "<expected>/<actual>\n\n": how many checks should pass, then how many did.

use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::thread::sleep;
use std::time::{Duration, Instant};

const TIMEOUT: Duration = Duration::from_secs(5);

struct Case {
    name: &'static str,
    expected_stdout: &'static str,
}

const CASES: &[Case] = &[Case {
    name: "src/input.corela sums to 10",
    expected_stdout: "10\n\n",
}];

fn repo_root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .expect("rtest/ must live inside the repo")
        .to_path_buf()
}

fn build(root: &Path) -> Result<(), String> {
    let out = Command::new("./build.sh")
        .current_dir(root)
        .output() // captured, so build chatter stays off the terminal
        .map_err(|e| format!("could not run build.sh: {e}"))?;
    if out.status.success() {
        Ok(())
    } else {
        Err(format!(
            "build.sh failed:\n{}",
            String::from_utf8_lossy(&out.stderr)
        ))
    }
}

/// Runs ./corela; kills it after TIMEOUT (e.g. when sum == 6 opens the window).
fn run_corela(root: &Path) -> Result<String, String> {
    let mut child = Command::new("./corela")
        .current_dir(root)
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|e| format!("could not run ./corela: {e}"))?;

    let start = Instant::now();
    let timed_out = loop {
        match child.try_wait() {
            Ok(Some(_)) => break false,
            Ok(None) if start.elapsed() > TIMEOUT => {
                let _ = child.kill();
                let _ = child.wait();
                break true;
            }
            Ok(None) => sleep(Duration::from_millis(50)),
            Err(e) => return Err(format!("waiting for ./corela: {e}")),
        }
    };

    let mut stdout = String::new();
    if let Some(mut pipe) = child.stdout.take() {
        let _ = pipe.read_to_string(&mut stdout);
    }
    if timed_out {
        Err(format!(
            "./corela did not exit within {TIMEOUT:?} (window opened?); stdout was {stdout:?}"
        ))
    } else {
        Ok(stdout)
    }
}

fn main() {
    let root = repo_root();
    let expected = CASES.len();
    let mut actual = 0;

    match build(&root) {
        Err(e) => eprintln!("FAIL (build): {e}"),
        Ok(()) => {
            for case in CASES {
                match run_corela(&root) {
                    Ok(out) if out == case.expected_stdout => actual += 1,
                    Ok(out) => eprintln!(
                        "FAIL {}: expected {:?}, got {:?}",
                        case.name, case.expected_stdout, out
                    ),
                    Err(e) => eprintln!("FAIL {}: {e}", case.name),
                }
            }
        }
    }

    print!("{expected}/{actual}\n\n");
    if actual != expected {
        std::process::exit(1);
    }
}
