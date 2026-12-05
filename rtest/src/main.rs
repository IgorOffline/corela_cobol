use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::thread::sleep;
use std::time::{Duration, Instant};

const TIMEOUT: Duration = Duration::from_secs(5);
const SUITES: [&str; 3] = ["test/silver", "test/gold", "test/platinum"];
const EXTENSION: &str = "corela";
const LEGA_FILE: &str = "lega.corela";
// How many folders deep a suite's programs can be
const MAX_DEPTH: usize = 4;

struct Case {
    path: PathBuf,
    name: String,
    gfx_main: bool,
    expect_window: bool,
}

const REPORT_START: &str = "Corela COBOL - ";
// corela has a window on Linux, unless built with --no-gfx, and none on
// Windows for now; it shows on an X11 display
fn has_window(no_gfx: bool) -> bool {
    !no_gfx && cfg!(target_os = "linux") && std::env::var_os("DISPLAY").is_some()
}
const BINARY: &str = if cfg!(windows) {
    "corela.exe"
} else {
    "corela"
};

struct Run {
    stdout: String,
    still_running: bool,
    exited_ok: bool,
}

// What a program prints comes first, and the counts of its asserts end
// stdout, on a line of their own: N/M and a blank line
fn all_asserts_passed(stdout: &str) -> bool {
    let Some(body) = stdout.strip_suffix("\n\n") else {
        return false;
    };
    let counts = body.rsplit_once('\n').map_or(body, |(_, last)| last);
    let Some((total, passed)) = counts.split_once('/') else {
        return false;
    };
    matches!(
        (total.parse::<u64>(), passed.parse::<u64>()),
        (Ok(total), Ok(passed)) if total == passed
    )
}

fn check(case: &Case, run: &Run) -> Result<(), String> {
    if case.expect_window {
        // The startup report comes as the window opens, and the asserts when
        // gfx_main ends, which closes it
        let asserts = run
            .stdout
            .strip_prefix(REPORT_START)
            .and_then(|report| report.split_once("\n\n"))
            .is_some_and(|(_, rest)| all_asserts_passed(rest));
        return if run.still_running {
            Err(format!(
                "the window stayed open for {TIMEOUT:?}; a test ends its gfx_main, as with \
                 sleep_ms 2_000_u32 then return exit_success; stdout {:?}",
                run.stdout
            ))
        } else if !run.exited_ok || !asserts {
            Err(format!(
                "expected exit 0, the startup report, then every assert passed, got {} and \
                 stdout {:?}",
                if run.exited_ok {
                    "exit 0"
                } else {
                    "a failing exit"
                },
                run.stdout
            ))
        } else {
            Ok(())
        };
    }
    let passed = all_asserts_passed(&run.stdout);
    if run.still_running {
        Err(format!(
            "did not exit within {TIMEOUT:?} (window opened?); stdout {:?}",
            run.stdout
        ))
    } else if !run.exited_ok || !passed {
        Err(format!(
            "expected exit 0 and every assert to pass, got {} and stdout {:?}",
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

fn first_joules(source: &str) -> impl Iterator<Item = &str> {
    source
        .lines()
        .filter_map(|line| line.split_whitespace().next())
}

fn load_case(root: &Path, path: PathBuf) -> Result<Case, String> {
    let name = path
        .strip_prefix(root)
        .unwrap_or(&path)
        .display()
        .to_string();
    let source = fs::read_to_string(&path).map_err(|e| format!("{name}: {e}"))?;
    // A case, the block of an expect_fail, runs with no window,
    // so only a gfx_main at the top level opens one
    let gfx_main = first_joules(&source).any(|a| a == "gfx_main");
    let mut depth = 0usize;
    let mut expect_window = false;
    for joule in first_joules(&source) {
        match joule {
            "di" => depth += 1,
            "do" => depth = depth.saturating_sub(1),
            "gfx_main" => expect_window |= depth == 0,
            _ => {}
        }
    }
    Ok(Case {
        path,
        name,
        gfx_main,
        expect_window,
    })
}

fn read_names(text: &str) -> Vec<String> {
    let mut names = Vec::new();
    for line in text.lines() {
        let mut joules = line.split_whitespace();
        let word = joules.next();
        if word != Some("mod") && word != Some("io_raw_import") {
            continue;
        }
        if let Some(name) = joules
            .next()
            .and_then(|literal| literal.strip_prefix('"'))
            .and_then(|literal| literal.strip_suffix("\"_str"))
        {
            names.push(name.to_owned());
        }
    }
    names
}

// The programs of dir and of its folders, down to MAX_DEPTH folders below
// the suite; each folder has its own lega.corela
fn find_programs(
    root: &Path,
    dir: &Path,
    depth: usize,
    paths: &mut Vec<PathBuf>,
) -> Result<(), String> {
    let shown = |path: &Path| {
        path.strip_prefix(root)
            .unwrap_or(path)
            .display()
            .to_string()
    };
    let entries = fs::read_dir(dir).map_err(|e| format!("{}: {e}", shown(dir)))?;
    for entry in entries {
        let path = entry.map_err(|e| format!("{}: {e}", shown(dir)))?.path();
        if path.is_dir() {
            if depth == MAX_DEPTH {
                return Err(format!(
                    "{}: a suite's folders go {MAX_DEPTH} deep at most",
                    shown(&path)
                ));
            }
            find_programs(root, &path, depth + 1, paths)?;
            continue;
        }
        let is_lega = path.file_name().is_some_and(|name| name == LEGA_FILE);
        if path.extension().is_some_and(|ext| ext == EXTENSION) && !is_lega {
            paths.push(path);
        }
    }
    Ok(())
}

fn find_cases(root: &Path, suite: &str) -> Result<Vec<PathBuf>, String> {
    let mut paths = Vec::new();
    find_programs(root, &root.join(suite), 0, &mut paths)?;
    // A file another program reads is part of that program, not a program;
    // corela reads it from the folder of the program
    let mut read = Vec::new();
    for path in &paths {
        let text = fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
        let dir = path.parent().unwrap_or(root);
        read.extend(read_names(&text).iter().map(|name| dir.join(name)));
    }
    paths.retain(|path| !read.contains(path));
    paths.sort();
    Ok(paths)
}

fn build(root: &Path, no_gfx: bool) -> Result<(), String> {
    let cargo = std::env::var("CARGO").unwrap_or_else(|_| "cargo".to_string());
    let mut args = vec!["run", "-q", "--manifest-path", "rbuild/Cargo.toml"];
    if no_gfx {
        args.extend(["--", "--no-gfx"]);
    }
    let out = Command::new(cargo)
        .args(args)
        .current_dir(root)
        .output()
        .map_err(|e| format!("could not run rbuild: {e}"))?;
    if out.status.success() {
        Ok(())
    } else {
        Err(format!(
            "rbuild failed:\n{}",
            String::from_utf8_lossy(&out.stderr)
        ))
    }
}

fn run_corela(root: &Path, case: &Case) -> Result<Run, String> {
    let mut child = Command::new(root.join(BINARY))
        .arg(&case.path)
        .current_dir(root)
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|e| format!("could not run {BINARY}: {e}"))?;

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
            Err(e) => return Err(format!("waiting for {BINARY}: {e}")),
        }
    };

    let mut stdout = String::new();
    if let Some(mut pipe) = child.stdout.take() {
        let _ = pipe.read_to_string(&mut stdout);
    }
    // Windows writes each \n of stdout as \r\n
    let stdout = stdout.replace("\r\n", "\n");
    Ok(Run {
        stdout,
        still_running,
        exited_ok,
    })
}

fn main() {
    let mut no_gfx = false;
    for argument in std::env::args().skip(1) {
        match argument.as_str() {
            "--no-gfx" => no_gfx = true,
            _ => {
                eprintln!("usage: cargo rtest [--no-gfx], not '{argument}'");
                std::process::exit(1);
            }
        }
    }
    let root = repo_root();
    let mut suites = Vec::new();
    for suite in SUITES {
        match find_cases(&root, suite) {
            Ok(paths) => suites.push(paths),
            Err(e) => {
                eprintln!("FAIL: {e}");
                std::process::exit(1);
            }
        }
    }

    let built = match build(&root, no_gfx) {
        Ok(()) => true,
        Err(e) => {
            eprintln!("FAIL (build): {e}");
            false
        }
    };

    let mut all_passed = built;
    let mut counts = Vec::new();
    for paths in suites {
        let mut expected = paths.len();
        let mut actual = 0;
        if built {
            for path in paths {
                let case = match load_case(&root, path) {
                    Ok(case) => case,
                    Err(e) => {
                        eprintln!("FAIL {e}");
                        continue;
                    }
                };
                // A corela without a window refuses gfx_main
                if case.gfx_main && !has_window(no_gfx) {
                    eprintln!("SKIP {}: corela has no window here", case.name);
                    expected -= 1;
                    continue;
                }
                let result = run_corela(&root, &case)
                    .and_then(|run| check(&case, &run))
                    .map_err(|e| format!("{}: {e}", case.name));
                match result {
                    Ok(()) => actual += 1,
                    Err(e) => eprintln!("FAIL {e}"),
                }
            }
        }
        all_passed &= actual == expected;
        counts.push(format!("{expected}/{actual}"));
    }

    print!("{}\n\n", counts.join(" "));
    if !all_passed {
        std::process::exit(1);
    }
}
