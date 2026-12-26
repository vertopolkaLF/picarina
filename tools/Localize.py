"""Generate the three Picarina language bindings from UTF-8 catalogs."""
import argparse
import json
from pathlib import Path
import re
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WORD = r"[a-z][a-z0-9]*(?:_[a-z0-9]+)*"
KEY = re.compile(fr"{WORD}(?:\.{WORD})+")
TOKEN = re.compile(fr"{{{{|}}}}|{{({WORD})}}|[^{{}}]+")
FORMS = {"en": ("one", "other"), "ru": ("one", "few", "many")}


def unique(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"duplicate {key}")
        obj[key] = value
    return obj


def parse(text):
    if not isinstance(text, str) or not text.strip():
        raise ValueError("empty or invalid text")
    text.encode("utf-8")
    if re.search(r"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]", text):
        raise ValueError("control character")
    tokens = []
    pos = 0
    while pos < len(text):
        match = TOKEN.match(text, pos)
        if not match:
            raise ValueError(f"invalid placeholder at {pos}")
        raw = match[0]
        tokens.append((match[1], raw[0] if raw in ("{{", "}}") else raw))
        pos = match.end()
    return tokens


def message(obj):
    if not isinstance(obj, dict) or set(obj) != set(FORMS):
        raise ValueError("expected en and ru")
    plural = isinstance(obj["en"], dict)
    variants = []
    args = None
    for lang, forms in FORMS.items():
        texts = obj[lang]
        if not plural:
            forms, texts = ("plain",), {"plain": texts}
        if not isinstance(texts, dict) or set(texts) != set(forms):
            raise ValueError(f"{lang} expected {forms}")
        for form in forms:
            tokens = parse(texts[form])
            names = sorted({name for name, _ in tokens if name})
            if plural and "count" not in names:
                raise ValueError("plural needs {count}")
            if args is not None and names != args:
                raise ValueError(f"{lang}.{form} placeholders {names} != {args}")
            args = names
            variants.append((lang, form, tokens))
    return args, variants


def catalog(directory):
    result = {}
    for path in sorted(directory.glob("*.json")):
        key = ""
        try:
            obj = json.loads(path.read_bytes().decode("utf-8"), object_pairs_hook=unique)
            if not isinstance(obj, dict) or not obj:
                raise ValueError("expected nonempty object")
            for key, data in obj.items():
                ident = "tr_" + key.replace(".", "_")
                if not KEY.fullmatch(key) or ident in result:
                    raise ValueError("invalid, duplicate or colliding key")
                result[ident] = message(data)
        except ValueError as exc:
            raise ValueError(f"{path}:{key}: {exc}") from exc
    if not result:
        raise ValueError("no catalogs")
    return result


HEAD = {
    "blood": """namespace picarina

@derive(Copy, Eq)
pub enum UiLang { En, Ru }""",
    "c": """#pragma once
#include <stdint.h>
#include <wchar.h>
typedef enum { PP_LANG_EN, PP_LANG_RU } PpLang;\nPpLang pp_ui_lang(void);""",
    "rust": """#[derive(Clone, Copy, PartialEq, Eq)]
pub enum UiLang { En, Ru }"""
}


def literal(s):
    return json.dumps(s, ensure_ascii=False)


def expr(target, tokens, dynamic):
    text = ""
    values = []
    for name, raw in tokens:
        if name:
            var = "p_" + name
            if target == "blood":
                text += "$" + "{" + var + "}"
            elif target == "rust":
                text += "{" + var + "}"
            else:
                text += "%u" if name == "count" else "%ls"
                values.append("(unsigned)p_count" if name == "count" else var)
        elif target == "blood":
            text += raw.replace("$", "$$")
        elif target == "rust" and dynamic:
            text += raw.replace("{", "{{").replace("}", "}}")
        elif target == "c" and dynamic:
            text += raw.replace("%", "%%")
        else:
            text += raw
    quoted = literal(text)
    if target == "rust" and dynamic:
        return f"format!({quoted})"
    if target == "c":
        if dynamic:
            return f"swprintf(out, cap, L{quoted}, " + ", ".join(values) + ")"
        return "L" + quoted
    return quoted


def function(target, ident, args, variants):
    params = []
    for name in args:
        var = "p_" + name
        num = name == "count"
        if target == "c":
            params.append(("uint32_t " if num else "const wchar_t *") + var)
        else:
            params.append(var + ": " + ("u32" if num else ("str" if target == "blood" else "&str")))
    tail = "".join(", " + p for p in params)
    if target == "c":
        ret = "int" if args else "const wchar_t *"
        tail += ", wchar_t *out, size_t cap" if args else ""
        signature = f"static inline {ret} {ident}(PpLang lang{tail})"
        ru = "lang == PP_LANG_RU"
    else:
        ret = "str" if target == "blood" else ("String" if args else "&'static str")
        signature = f"pub fn {ident}(lang: UiLang{tail}) -> {ret}"
        ru = "lang == " + (".Ru" if target == "blood" else "UiLang::Ru")
    lines = [signature + " {"]
    if target == "c" and args:
        lines.append("    if (!out || !cap) return -1;")
        lines.append("    int written;")
    for lang in ("ru", "en"):
        indent = "        " if lang == "ru" else "    "
        if lang == "ru":
            lines.append("    if (" + ru + ") {" if target == "c" else "    if " + ru + " {")
        for language, form, tokens in variants:
            if language != lang:
                continue
            cond = ""
            if form == "one":
                cond = "p_count == 1" if lang == "en" else "p_count % 10 == 1 && p_count % 100 != 11"
            if form == "few":
                cond = "p_count % 10 >= 2 && p_count % 10 <= 4 && (p_count % 100 < 12 || p_count % 100 > 14)"
            if target == "blood":
                cond = re.sub(r"\b\d+\b", r"\g<0>u32", cond)
            value = expr(target, tokens, bool(args))
            if target == "c" and args:
                action = f"written = {value}; goto finish;"
            elif target == "blood" and lang == "en" and not cond:
                action = value
            else:
                action = "return " + value + ("" if target == "blood" else ";")
            if cond:
                test = f"({cond})" if target == "c" else cond
                action = f"if {test} {{ {action} }}"
            lines.append(indent + action)
        if lang == "ru":
            lines.append("    }")
    if target == "c" and args:
        lines.extend(["finish:", "    if (written < 0 || (size_t)written >= cap) { out[0] = 0; return -1; }",
                      "    return written;"])
    return "\n".join(lines + ["}"])


OUTPUTS = {"blood": "src/localized.blood", "c": "native/localized.h", "rust": "locales/localized.rs"}


def generate(root, check):
    entries = catalog(root / "locales")
    stale = []
    for target, path in OUTPUTS.items():
        blocks = [HEAD[target]]
        for ident, (args, variants) in sorted(entries.items()):
            blocks.append(function(target, ident, args, variants))
        data = ("// Generated by tools/Localize.py\n" + "\n\n".join(blocks) + "\n").encode()
        dest = root / path
        if not dest.exists() or dest.read_bytes() != data:
            if check:
                stale.append(path)
            else:
                with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as tmp:
                    tmp.write(data)
                try:
                    Path(tmp.name).replace(dest)
                finally:
                    Path(tmp.name).unlink(missing_ok=True)
    if stale:
        raise ValueError(f"stale {stale}, run python tools/Localize.py")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    try:
        generate(ROOT, parser.parse_args().check)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
