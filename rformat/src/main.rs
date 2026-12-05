use std::fs;
use std::path::{Path, PathBuf};
use std::process::exit;

const INDENT: &str = "  ";
const EXTENSION: &str = "corela";

enum Line<'a> {
    Blank,
    Comment(&'a str),
    Code(Vec<&'a str>),
}

fn is_space(c: char) -> bool {
    matches!(c, ' ' | '\t' | '\n' | '\r' | '\x0b' | '\x0c')
}

fn classify(raw: &str) -> Line<'_> {
    let line = raw.trim_matches(is_space);
    if line.is_empty() {
        Line::Blank
    } else if line.starts_with("//") {
        Line::Comment(line)
    } else {
        Line::Code(split_joules(line))
    }
}

fn split_joules(line: &str) -> Vec<&str> {
    let mut joules = Vec::new();
    let mut start = None;
    let mut quoted = false;
    for (at, c) in line.char_indices() {
        if !quoted && matches!(c, ' ' | '\t' | '\r') {
            if let Some(from) = start.take() {
                joules.push(&line[from..at]);
            }
            continue;
        }
        start.get_or_insert(at);
        quoted ^= c == '"';
    }
    if let Some(from) = start {
        joules.push(&line[from..]);
    }
    joules
}

fn block_joule<'a>(joules: &[&'a str]) -> Option<&'a str> {
    match joules {
        [joule @ ("main" | "gfx_main" | "di" | "do")] => Some(*joule),
        _ => None,
    }
}

fn format(source: &str) -> String {
    let mut out: Vec<String> = Vec::new();
    let mut depth: usize = 0;
    let mut pending_blank = false;
    let mut after_opener = true;

    for raw in source.split('\n') {
        let (text, block, head) = match classify(raw) {
            Line::Blank => {
                pending_blank |= !after_opener;
                continue;
            }
            Line::Comment(text) => (text.to_string(), None, ""),
            Line::Code(joules) => (joules.join(" "), block_joule(&joules), joules[0]),
        };
        let nested = matches!(
            head,
            "then" | "and" | "or" | "str_add" | "shift_or" | "with"
        );
        let continuation = nested || head == "else";
        if block == Some("do") {
            depth = depth.saturating_sub(1);
        }
        if pending_blank && !continuation && !matches!(block, Some("di" | "do")) {
            out.push(String::new());
        }
        pending_blank = false;
        // A line that goes on is one in from its line, at the top level too,
        // where a val goes on with then, str_add, shift_or and with
        let indent = depth + usize::from(nested);
        out.push(format!("{}{text}", INDENT.repeat(indent)));
        if block == Some("di") {
            depth += 1;
        }
        after_opener = matches!(block, Some("main" | "gfx_main" | "di"));
    }

    if out.is_empty() {
        String::new()
    } else {
        out.join("\n") + "\n"
    }
}

fn same_program(a: &str, b: &str) -> bool {
    let content = |s: &str| -> Vec<String> {
        s.split('\n')
            .filter_map(|raw| match classify(raw) {
                Line::Blank => None,
                Line::Comment(text) => Some(text.to_string()),
                Line::Code(joules) => Some(joules.join(" ")),
            })
            .collect()
    };
    content(a) == content(b)
}

fn collect(dir: &Path, files: &mut Vec<PathBuf>) -> Result<(), String> {
    let entries = fs::read_dir(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    let mut paths = Vec::new();
    for entry in entries {
        let entry = entry.map_err(|e| format!("{}: {e}", dir.display()))?;
        paths.push(entry.path());
    }
    paths.sort();
    for path in paths {
        if path.is_dir() {
            collect(&path, files)?;
        } else if path.extension().is_some_and(|ext| ext == EXTENSION) {
            files.push(path);
        }
    }
    Ok(())
}

fn format_file(path: &Path, name: &str) -> Result<(), String> {
    let old = fs::read_to_string(path).map_err(|e| format!("{name}: {e}"))?;
    let new = format(&old);
    if new == old {
        return Ok(());
    }
    if !same_program(&old, &new) {
        return Err(format!(
            "{name}: internal error: formatting would change more than \
             whitespace; file left untouched"
        ));
    }
    fs::write(path, &new).map_err(|e| format!("{name}: {e}"))
}

fn main() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .expect("rformat/ must live inside the repo");

    let mut files = Vec::new();
    if let Err(e) = collect(&root.join("src"), &mut files) {
        eprintln!("rformat: {e}");
        exit(1);
    }

    let mut failed = false;
    for file in &files {
        let name = file
            .strip_prefix(root)
            .unwrap_or(file)
            .display()
            .to_string();
        if let Err(e) = format_file(file, &name) {
            eprintln!("rformat: {e}");
            failed = true;
        }
    }
    if failed {
        exit(1);
    }
}
