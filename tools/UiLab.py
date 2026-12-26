"""Build the standalone Blood component catalogue against a private source snapshot."""
import argparse
from collections import defaultdict
from pathlib import Path
import hashlib
import json
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"
OUTPUT = DIST / "Picarina.UI-Lab.exe"
LAB = Path(__file__).with_name("ui_lab.blood.in")

# One row per implementation. Only group wrappers that call the same renderer.
GROUPS = {
    "draw_neon_pill_core": "draw_btn_primary draw_btn_secondary draw_btn_danger draw_btn_danger_solid draw_shortcut_button draw_icon_btn",
    "draw_icon_btn": "draw_delete_button",
    "draw_text_input": "form_input capture_text_box",
    "draw_format_selector": "draw_output_formats",
}
FUNC = re.compile(r"^\s*(?:(?:pub|priv)\s+)?fn\s+([\w.]+)\s*\(")
CALL = re.compile(r"\b([a-z_]\w*)\s*\(")
RAW = re.compile(r"\bv\.(on_click|text_field|slider|on_input|button_box|button|on_drag)\b|\b(neon_interaction)\(")


def literal(value):
    return json.dumps(value, ensure_ascii=False)


def index(root):
    defs, uses, raw = {}, defaultdict(list), defaultdict(list)
    lab = LAB.read_text("utf8")
    row = re.compile(r'lab_row\(mut v, s, "([^"]+)"')
    keys = set(row.findall(lab))
    buttons = row.findall(lab.split("fn lab_buttons(")[1].split("fn lab_controls(")[0])
    for path in sorted((root / "src").glob("*.blood")):
        if path.stem.endswith("_tests") or path.stem == "font_lab":
            continue
        owner = ""
        for line, original in enumerate(path.read_text("utf8").splitlines(), 1):
            code = re.sub(r'"(?:\\.|[^"\\])*"|//.*', "", original)
            found = FUNC.match(code)
            if found:
                owner = found[1]
                defs[owner] = f"{path.name}:{line}"
                code = code[found.end():]
            site = f"{path.name}:{line}    {owner}"
            for name in CALL.findall(code):
                uses[name].append((owner, site))
            if m := RAW.search(code):
                raw[owner].append(f"{site}    {m[1] or m[2]}")
    for base, wrappers in GROUPS.items():
        for wrapper in wrappers.split():
            if not any(owner == wrapper for owner, _ in uses[base]):
                raise ValueError(f"Recheck grouping: {wrapper} no longer calls {base}")
    def variants_of(key):
        for name in GROUPS.get(key, "").split():
            yield name
            yield from variants_of(name)

    rows = {}
    for key in sorted(keys):
        names = [key, *variants_of(key)]
        notes = []
        count = 0
        for name in names:
            sites = [site for owner, site in uses[name] if owner not in names]
            count += len(sites)
            notes += [f"{name}    {defs[name]}"] + ["    " + site for site in sites]
        rows[key] = (f"{count} call site" + ("" if count == 1 else "s"), notes)
    known = keys | {w for items in GROUPS.values() for w in items.split()}
    audit = [s for owner, sites in raw.items() if owner not in known for s in sites]
    extra = [f"{k}    {v}" for k, v in defs.items() if k.startswith("draw_") and k not in known]
    native = []
    win32 = re.compile(r'\b(CreateWindowEx?W|MessageBoxW|DrawTextW|DrawTextExW)\(')
    for path in sorted((root / "native").glob("*.[ch]")):
        lines = [str(i) for i, line in enumerate(path.read_text("utf8").splitlines(), 1)
                 if not line.lstrip().startswith("//") and win32.search(line)]
        for start in range(0, len(lines), 11):
            native.append(f"native/{path.name}    " + ", ".join(lines[start:start+11]))
    output = ["namespace picarina", "", "fn lab_sites(key: str) -> Vec<str> {", "    match key {"]
    renderers = []
    for key in buttons:
        if any(owner == key for owner, _ in uses["draw_pill_surface"]):
            base = "draw_pill_surface"
        elif key in raw:
            base = "direct interaction"
        else:
            base = "custom"
        variants = variants_of(key)
        renderers.append(f"{key}    {defs[key]}    {base}")
        renderers.extend(f"    {name}    {defs[name]}" for name in variants)
    for key, lines in [("buttons", renderers), ("audit", audit), ("other", extra), ("native", native)]:
        rows[key] = (str(len(lines)), lines)
    for key, (_, lines) in rows.items():
        output.append(f'        "{key}" => {literal(lines)}')
    output += ["        _ => []", "    }", "}", "fn lab_count(key: str) -> str {", "    match key {"]
    for key, (count, _) in rows.items():
        output.append(f'        "{key}" => "{count}"')
    output += ['        _ => ""', "    }", "}"]
    return "\n".join(output) + "\n"


def build():
    DIST.mkdir(exist_ok=True)
    build_scripts = [ROOT / "tools" / name for name in ("Build.ps1", "CheckWindowsApp.ps1")]
    inputs = [Path(__file__), LAB, ROOT / "package.blood", ROOT / "package.lock", *build_scripts]
    for folder in ("src", "native"):
        inputs.extend(sorted(p for p in (ROOT / folder).iterdir() if p.is_file()))
    digest = hashlib.sha256()
    for path in inputs:
        digest.update(path.name.encode())
        digest.update(path.read_bytes())
    stamp = OUTPUT.with_suffix(".stamp")
    if OUTPUT.exists() and stamp.exists() and stamp.read_text() == digest.hexdigest():
        return
    with tempfile.TemporaryDirectory(dir=DIST, prefix="lab-") as temp:
        stage = Path(temp)
        for folder in ("src", "native"):
            shutil.copytree(ROOT / folder, stage / folder)
        for name in ("package.blood", "package.lock"):
            shutil.copy2(ROOT / name, stage)
        if (ROOT / ".blood/pkgs").exists():
            shutil.copytree(ROOT / ".blood/pkgs", stage / ".blood/pkgs")
        (stage / "src/lab_sites.blood").write_text(index(stage), encoding="utf8")
        shutil.copy2(LAB, stage / "src/ui_lab.blood")
        # Use the same DirectWrite and software renderer as the installed app.
        (stage / "tools").mkdir()
        for script in build_scripts:
            shutil.copy2(script, stage / "tools")
        subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                        "tools/Build.ps1", "-Lab", "uilab", "-Output", str(stage / OUTPUT.name)],
                       cwd=stage, check=True, creationflags=subprocess.CREATE_NO_WINDOW)
        (stage / OUTPUT.name).replace(OUTPUT)
        stamp.write_text(digest.hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", action="store_true", help="Compile without opening the lab")
    args = parser.parse_args()
    build()
    if not args.build:
        subprocess.Popen([str(OUTPUT)], cwd=DIST)
