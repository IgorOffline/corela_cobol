use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::thread::sleep;
use std::time::{Duration, Instant};

const TIMEOUT: Duration = Duration::from_secs(5);

struct Case {
    name: &'static str,
    expected_stdout: &'static str,
    expect_window: bool,
}

const CASES: &[Case] = &[Case {
    name: "src/input.corela (main): pass only, 0/0 asserts, exits without a window",
    expected_stdout: "0/0\n\n",
    expect_window: false,
}];

const REPORT_START: &str = "Corela COBOL - ";

struct Run {
    stdout: String,
    still_running: bool,
    exited_ok: bool,
}

fn check(case: &Case, run: &Run) -> Result<(), String> {
    if case.expect_window {
        let report = run
            .stdout
            .strip_prefix(case.expected_stdout)
            .is_some_and(|rest| rest.starts_with(REPORT_START));
        if !run.still_running {
            Err(format!(
                "expected the window to stay open, but corela exited; stdout {:?}",
                run.stdout
            ))
        } else if !report {
            Err(format!(
                "expected stdout {:?} followed by the startup report, got {:?}",
                case.expected_stdout, run.stdout
            ))
        } else {
            Ok(())
        }
    } else if run.still_running {
        Err(format!(
            "did not exit within {TIMEOUT:?} (window opened?); stdout {:?}",
            run.stdout
        ))
    } else if !run.exited_ok || run.stdout != case.expected_stdout {
        Err(format!(
            "expected exit 0 and stdout {:?}, got {} and {:?}",
            case.expected_stdout,
            if run.exited_ok {
                "exit 0"
            } else {
                "a failing exit"
            },
            run.stdout
        ))
    } else {
        Ok(())
    }
}

fn repo_root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .expect("rtest/ must live inside the repo")
        .to_path_buf()
}

fn build(root: &Path) -> Result<(), String> {
    let out = Command::new("./build.sh")
        .current_dir(root)
        .output()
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

fn run_corela(root: &Path) -> Result<Run, String> {
    let mut child = Command::new("./corela")
        .current_dir(root)
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|e| format!("could not run ./corela: {e}"))?;

    let start = Instant::now();
    let (still_running, exited_ok) = loop {
        match child.try_wait() {
            Ok(Some(status)) => break (false, status.success()),
            Ok(None) if start.elapsed() > TIMEOUT => {
                let _ = child.kill();
                let _ = child.wait();
                break (true, false);
            }
            Ok(None) => sleep(Duration::from_millis(50)),
            Err(e) => return Err(format!("waiting for ./corela: {e}")),
        }
    };

    let mut stdout = String::new();
    if let Some(mut pipe) = child.stdout.take() {
        let _ = pipe.read_to_string(&mut stdout);
    }
    Ok(Run {
        stdout,
        still_running,
        exited_ok,
    })
}

fn main() {
    let root = repo_root();
    let expected = CASES.len();
    let mut actual = 0;

    match build(&root) {
        Err(e) => eprintln!("FAIL (build): {e}"),
        Ok(()) => {
            for case in CASES {
                match run_corela(&root).and_then(|run| check(case, &run)) {
                    Ok(()) => actual += 1,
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
