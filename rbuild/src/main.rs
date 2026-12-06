use std::fs;
use std::path::{Path, PathBuf};
use std::process::{exit, Command};
use std::sync::Mutex;
use std::thread;

const GLIB: &str = "../glib-2.91.0";
const GLIB_VERSION: &str = "2.91.0";
const SOKOL: &str = "../sokol";
const FONTSTASH: &str = "../gfx/fontstash/src/fontstash.h";
const STB_TRUETYPE: &str = "../gfx/stb/stb_truetype.h";
const FONT_DIR: &str = "build/font";
const CSRC: &str = "csrc";
const BUILD: &str = "build";

const GLIB_FLAGS: [&str; 7] = [
    "-std=gnu11",
    "-O2",
    "-flto",
    "-fPIC",
    "-w",
    "-DGLIB_COMPILATION",
    "-DG_LOG_DOMAIN=\"GLib\"",
];

const GLIB_MADE: &str = "glib.made";
const LANG: [&str; 9] = [
    "corela_decode",
    "corela_eval",
    "corela_gfx",
    "corela_ini",
    "corela_lang",
    "corela_memory",
    "corela_mod",
    "corela_rec",
    "corela_scan",
];
const MSYS2_SHELLS: [&str; 3] = ["MINGW64", "UCRT64", "CLANG64"];
// The GLib sources that meson adds on Linux to those of glib_sources
const GLIB_UNIX_SOURCES: [&str; 10] = [
    "glib-unix.c",
    "giounix.c",
    "gspawn-posix.c",
    "gjournal-private.c",
    "deprecated/gallocator.c",
    "deprecated/gcache.c",
    "deprecated/gcompletion.c",
    "deprecated/grel.c",
    "deprecated/gthread-deprecated.c",
    "libcharset/localcharset.c",
];

enum Platform {
    Linux,
    Msys2,
}

struct Build {
    root: PathBuf,
    platform: Platform,
    // The window of gfx_main, with sokol on X11; on Linux, unless --no-gfx
    gfx: bool,
    cc: String,
    cflags: Vec<String>,
    ldflags: Vec<String>,
    // The flags of GLib for corela: include directories, then libraries
    glib_cflags: Vec<String>,
    glib_libs: Vec<String>,
}

fn fail(message: &str) -> ! {
    eprintln!("rbuild: {message}");
    exit(1)
}

fn note(message: &str) {
    println!("rbuild: {message}");
}

fn strings(words: &[&str]) -> Vec<String> {
    words.iter().map(|word| word.to_string()).collect()
}

fn found(program: &str) -> bool {
    Command::new(program).arg("--version").output().is_ok()
}

// Runs a program in dir, and fails with its output when it fails
fn run(dir: &Path, program: &str, args: &[String]) {
    let output = Command::new(program)
        .args(args)
        .current_dir(dir)
        .output()
        .unwrap_or_else(|e| fail(&format!("can't run {program}: {e}")));
    if !output.status.success() {
        fail(&format!(
            "{program} {} failed:\n{}{}",
            args.join(" "),
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        ));
    }
}

fn capture(program: &str, args: &[&str]) -> String {
    let output = Command::new(program)
        .args(args)
        .output()
        .unwrap_or_else(|e| fail(&format!("can't run {program}: {e}")));
    if !output.status.success() {
        fail(&format!(
            "{program} {} failed:\n{}",
            args.join(" "),
            String::from_utf8_lossy(&output.stderr)
        ));
    }
    String::from_utf8_lossy(&output.stdout).into_owned()
}

fn platform() -> Platform {
    if cfg!(target_os = "linux") {
        return Platform::Linux;
    }
    if cfg!(windows) {
        let shell = std::env::var("MSYSTEM").unwrap_or_default();
        if MSYS2_SHELLS.contains(&shell.as_str()) {
            return Platform::Msys2;
        }
        fail(&format!(
            "on Windows, corela builds in a 64-bit MSYS2 shell, {}, but MSYSTEM is '{shell}'",
            MSYS2_SHELLS.join(", ")
        ));
    }
    fail("corela builds on Linux, and on Windows in a 64-bit MSYS2 shell; macOS is not supported")
}

fn source_files(root: &Path) -> Vec<PathBuf> {
    let mut files = Vec::new();
    for dir in [root.join(CSRC), root.join(CSRC).join("lang")] {
        let entries =
            fs::read_dir(&dir).unwrap_or_else(|e| fail(&format!("{}: {e}", dir.display())));
        for entry in entries.flatten() {
            let path = entry.path();
            if path.extension().is_some_and(|ext| ext == "c" || ext == "h") {
                files.push(path);
            }
        }
    }
    files.sort();
    files
}

// Formats the sources: csrc/ with clang-format, the Rust tools with cargo
// fmt, and src/ with rformat. A formatter that isn't there is skipped
fn format(root: &Path) {
    if found("clang-format") {
        let mut args = strings(&["-i"]);
        for file in source_files(root) {
            args.push(file.display().to_string());
        }
        run(root, "clang-format", &args);
    } else {
        note("clang-format isn't there, so csrc/ is not formatted");
    }
    let cargo = std::env::var("CARGO").unwrap_or_else(|_| "cargo".to_string());
    for tool in ["rbuild", "rtest", "rformat"] {
        run(&root.join(tool), &cargo, &strings(&["fmt"]));
    }
    run(&root.join("rformat"), &cargo, &strings(&["run", "-q"]));
}

// The C sources of glib_sources in GLib's meson.build, but gregex.c
fn glib_sources(glib: &Path) -> Vec<String> {
    let meson = glib.join("glib").join("meson.build");
    let text =
        fs::read_to_string(&meson).unwrap_or_else(|e| fail(&format!("{}: {e}", meson.display())));
    let mut sources = Vec::new();
    let mut inside = false;
    for line in text.lines() {
        if line.starts_with("glib_sources += files(") {
            inside = true;
        }
        if inside {
            for (index, part) in line.split('\'').enumerate() {
                if index % 2 == 1 && part.ends_with(".c") && part != "gregex.c" {
                    sources.push(part.to_string());
                }
            }
        }
        if inside && line.starts_with(')') {
            inside = false;
        }
    }
    sources.extend(strings(&GLIB_UNIX_SOURCES));
    sources
}

// Compiles each job, a list of arguments to the compiler, on every core
fn compile_all(cc: &str, root: &Path, jobs: Vec<Vec<String>>) -> Result<(), String> {
    let queue = Mutex::new(jobs);
    let failures = Mutex::new(Vec::new());
    let workers = thread::available_parallelism().map_or(4, |n| n.get());
    thread::scope(|scope| {
        for _ in 0..workers {
            scope.spawn(|| loop {
                let Some(args) = queue.lock().unwrap().pop() else {
                    break;
                };
                let output = Command::new(cc).args(&args).current_dir(root).output();
                let message = match output {
                    Ok(output) if output.status.success() => {
                        let warnings = String::from_utf8_lossy(&output.stderr);
                        eprint!("{warnings}");
                        continue;
                    }
                    Ok(output) => String::from_utf8_lossy(&output.stderr).into_owned(),
                    Err(e) => format!("can't run {cc}: {e}"),
                };
                failures.lock().unwrap().push(message);
            });
        }
    });
    let failures = failures.into_inner().unwrap();
    if failures.is_empty() {
        Ok(())
    } else {
        Err(format!("compiling failed:\n{}", failures.join("\n")))
    }
}

// Builds GLib into build/libglib-2.0.a once, with the config.h and
// glibconfig.h that meson would generate on x86_64 Linux
fn build_glib(build: &Build) {
    let root = &build.root;
    let out = root.join(BUILD);
    let made = format!("{GLIB_VERSION} {} {}\n", build.cc, GLIB_FLAGS.join(" "));
    if out.join("libglib-2.0.a").is_file()
        && fs::read_to_string(out.join(GLIB_MADE)).ok().as_deref() == Some(made.as_str())
    {
        return;
    }
    note(&format!(
        "building GLib {GLIB_VERSION} into {BUILD}/ (one-time, a few seconds)..."
    ));
    let glib = root.join(GLIB);
    let _ = fs::remove_dir_all(&out);
    for dir in [out.join("glib"), out.join("obj")] {
        fs::create_dir_all(&dir).unwrap_or_else(|e| fail(&format!("{}: {e}", dir.display())));
    }
    fs::copy(root.join("glib-config/config.h"), out.join("config.h"))
        .unwrap_or_else(|e| fail(&format!("glib-config/config.h: {e}")));
    let path = |p: PathBuf| p.display().to_string();
    let python = |args: Vec<String>| {
        let mut all = vec!["-I".to_string()];
        all.extend(args);
        run(root, "python3", &all);
    };
    python(vec![
        "glib-config/gen_glibconfig.py".to_string(),
        path(glib.join("glib/glibconfig.h.in")),
        path(out.join("glib/glibconfig.h")),
    ]);
    let visibility = path(glib.join("tools/gen-visibility-macros.py"));
    python(vec![
        visibility.clone(),
        GLIB_VERSION.to_string(),
        "versions-macros".to_string(),
        path(glib.join("glib/gversionmacros.h.in")),
        path(out.join("glib/gversionmacros.h")),
    ]);
    python(vec![
        visibility,
        GLIB_VERSION.to_string(),
        "visibility-macros".to_string(),
        "GLIB".to_string(),
        path(out.join("glib/glib-visibility.h")),
    ]);
    let mut jobs = Vec::new();
    let mut objects = Vec::new();
    for source in glib_sources(&glib) {
        let object = out
            .join("obj")
            .join(format!("{}.o", source.replace('/', "_")));
        let mut args = strings(&GLIB_FLAGS);
        args.push("-DGLIB_CHARSETALIAS_DIR=\"/usr/local/lib\"".to_string());
        for include in [
            out.clone(),
            out.join("glib"),
            glib.clone(),
            glib.join("glib"),
        ] {
            args.push(format!("-I{}", path(include)));
        }
        args.push("-c".to_string());
        args.push(path(glib.join("glib").join(&source)));
        args.push("-o".to_string());
        args.push(path(object.clone()));
        objects.push(path(object));
        jobs.push(args);
    }
    // A failure leaves no half-built GLib behind
    if let Err(message) = compile_all(&build.cc, root, jobs) {
        let _ = fs::remove_dir_all(&out);
        fail(&message);
    }
    let mut args = strings(&["rcs"]);
    args.push(path(out.join("libglib-2.0.a")));
    args.extend(objects);
    run(root, "ar", &args);
    fs::write(out.join(GLIB_MADE), made).unwrap_or_else(|e| fail(&format!("{GLIB_MADE}: {e}")));
}

// The language of corela_lega/lega.corela,
// as a C string inbuild/corela_lega.h
fn embed_lega(root: &Path) {
    let source = root.join("corela_lega/lega.corela");
    let text = fs::read(&source).unwrap_or_else(|e| fail(&format!("{}: {e}", source.display())));
    let mut c = String::from("static const char CORELA_LEGA_LANGUAGE[] = \"");
    for byte in text {
        match byte {
            b'\\' => c.push_str("\\\\"),
            b'"' => c.push_str("\\\""),
            b'\n' => c.push_str("\\n\"\n    \""),
            b'\t' => c.push_str("\\t"),
            b' '..=b'~' => c.push(byte as char),
            _ => c.push_str(&format!("\\{byte:03o}")),
        }
    }
    c.push_str("\";\n");
    let header = root.join(BUILD).join("corela_lega.h");
    fs::write(&header, c).unwrap_or_else(|e| fail(&format!("{}: {e}", header.display())));
}

fn configure(root: PathBuf, sanitize: bool, no_gfx: bool) -> Build {
    let platform = platform();
    // Windows has no window for now, so --no-gfx changes nothing there
    let gfx = matches!(platform, Platform::Linux) && !no_gfx;
    if gfx && !root.join(SOKOL).join("sokol_app.h").is_file() {
        fail(&format!(
            "the window of gfx_main is built with sokol, and {SOKOL} has no \
             sokol_app.h; cargo rbuild --no-gfx builds corela without it"
        ));
    }
    for header in [FONTSTASH, STB_TRUETYPE] {
        if gfx && !root.join(header).is_file() {
            fail(&format!(
                "the window of gfx_main draws text with {header}, which isn't \
                 there; cargo rbuild --no-gfx builds corela without it"
            ));
        }
    }
    if no_gfx {
        note("--no-gfx (no window, so no gfx_main)");
    }
    let cc = std::env::var("CC").unwrap_or_else(|_| "clang".to_string());
    let mut cflags = strings(&["-std=c11", "-Wall", "-Wextra", "-O2"]);
    let mut ldflags = Vec::new();
    // On Linux the linker optimizes corela and the GLib built with it as one
    // program; MSYS2 links the GLib of its packages
    if matches!(platform, Platform::Linux) {
        cflags.push("-flto".to_string());
        ldflags.push("-flto".to_string());
    }
    if sanitize {
        if !matches!(platform, Platform::Linux) {
            fail("--sanitize builds on Linux only");
        }
        let san = strings(&[
            "-fsanitize=address,undefined",
            "-fno-sanitize-recover=undefined",
        ]);
        cflags = strings(&[
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-O1",
            "-g",
            "-fno-omit-frame-pointer",
        ]);
        cflags.extend(san.clone());
        // The sanitizer is the allocator, so os_heap_bytes asks it
        cflags.push("-DCORELA_SANITIZE".to_string());

        ldflags = san;
        ldflags.push("-flto".to_string());
        note("--sanitize (ASan + UBSan)");
    }
    let (glib_cflags, glib_libs) = match platform {
        Platform::Linux => {
            let glib = root.join(GLIB);
            let out = root.join(BUILD);
            let mut includes = Vec::new();
            for include in [
                out.clone(),
                out.join("glib"),
                glib.clone(),
                glib.join("glib"),
            ] {
                includes.push(format!("-I{}", include.display()));
            }
            let mut libs = vec![out.join("libglib-2.0.a").display().to_string()];
            if gfx {
                cflags.push("-DCORELA_GFX".to_string());
                libs.extend(strings(&["-lX11", "-lXi", "-lXcursor", "-lGL"]));
            }
            libs.extend(strings(&["-ldl", "-lm"]));
            (includes, libs)
        }
        Platform::Msys2 => {
            let split = |text: String| -> Vec<String> {
                text.split_whitespace().map(str::to_string).collect()
            };
            (
                split(capture("pkg-config", &["--cflags", "glib-2.0"])),
                split(capture("pkg-config", &["--libs", "glib-2.0"])),
            )
        }
    };
    Build {
        root,
        platform,
        gfx,
        cc,
        cflags,
        ldflags,
        glib_cflags,
        glib_libs,
    }
}

fn object(build: &Build, name: &str) -> PathBuf {
    build.root.join(BUILD).join(format!("{name}.o"))
}

// corela.c and the language in csrc/lang, and with gfx the window and its
// report, compiled into build/, then linked into corela
fn build_corela(build: &Build) {
    let root = &build.root;
    let build_dir = root.join(BUILD);
    fs::create_dir_all(&build_dir).unwrap_or_else(|e| fail(&format!("{BUILD}: {e}")));
    embed_lega(root);
    let mut sources = vec![("corela".to_string(), root.join(CSRC).join("corela.c"))];
    for name in LANG {
        sources.push((
            name.to_string(),
            root.join(CSRC).join("lang").join(format!("{name}.c")),
        ));
    }
    if build.gfx {
        sources.push((
            "corela_report".to_string(),
            root.join(CSRC).join("corela_report.c"),
        ));
    }
    let mut jobs = Vec::new();
    let mut objects = Vec::new();
    for (name, source) in sources {
        let mut args = build.cflags.clone();
        args.push(format!("-I{}", root.join(CSRC).display()));
        args.push(format!("-I{}", build_dir.display()));
        args.extend(build.glib_cflags.clone());
        args.extend([
            "-c".to_string(),
            source.display().to_string(),
            "-o".to_string(),
        ]);
        args.push(object(build, &name).display().to_string());
        objects.push(object(build, &name).display().to_string());
        jobs.push(args);
    }
    if build.gfx {
        let font_dir = root.join(FONT_DIR);
        fs::create_dir_all(&font_dir).unwrap_or_else(|e| fail(&format!("{FONT_DIR}: {e}")));
        for header in [FONTSTASH, STB_TRUETYPE] {
            let source = root.join(header);
            let name = source.file_name().expect("a header is a file");
            fs::copy(&source, font_dir.join(name))
                .unwrap_or_else(|e| fail(&format!("{header}: {e}")));
        }
        let mut args = build.cflags.clone();
        args.push("-pthread".to_string());
        args.push(format!("-I{}", root.join(SOKOL).display()));
        args.push(format!("-I{}", font_dir.display()));
        // The window runs the program, so it sees corela_lang.h and GLib
        args.push(format!("-I{}", root.join(CSRC).display()));
        args.extend(build.glib_cflags.clone());
        args.extend([
            "-c".to_string(),
            root.join(CSRC)
                .join("corela_window.c")
                .display()
                .to_string(),
        ]);
        args.extend([
            "-o".to_string(),
            object(build, "corela_window").display().to_string(),
        ]);
        objects.push(object(build, "corela_window").display().to_string());
        jobs.push(args);
    }
    if let Err(message) = compile_all(&build.cc, root, jobs) {
        fail(&message);
    }
    let binary = if matches!(build.platform, Platform::Msys2) {
        "corela.exe"
    } else {
        "corela"
    };
    let mut args = build.ldflags.clone();
    if matches!(build.platform, Platform::Linux) {
        args.push("-pthread".to_string());
    }
    args.extend(objects);
    args.extend(build.glib_libs.clone());
    args.extend(["-o".to_string(), root.join(binary).display().to_string()]);
    run(root, &build.cc, &args);
}

fn main() {
    let mut sanitize = false;
    let mut no_gfx = false;
    for argument in std::env::args().skip(1) {
        match argument.as_str() {
            "--sanitize" => sanitize = true,
            "--no-gfx" => no_gfx = true,
            _ => fail(&format!(
                "usage: cargo rbuild [--sanitize] [--no-gfx], not '{argument}'"
            )),
        }
    }
    let root = Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .expect("rbuild/ lives inside the repo")
        .to_path_buf();
    let build = configure(root, sanitize, no_gfx);
    if !found(&build.cc) {
        fail(&format!(
            "the C compiler {} isn't there; CC names another",
            build.cc
        ));
    }
    format(&build.root);
    if matches!(build.platform, Platform::Linux) {
        build_glib(&build);
    }
    build_corela(&build);
}
