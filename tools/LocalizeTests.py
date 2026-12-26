"""Run in a private temporary package. No Picarina processes are started."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

import Localize as loc


class Localization(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for folder in ("locales", "native", "src"):
            (self.root / folder).mkdir()
        self.core = self.root / "locales/core.json"
        self.core.write_bytes((loc.ROOT / "locales/core.json").read_bytes())
        self.extra = self.root / "locales/extra.json"

    def test_invalid(self):
        for bad in [
            b'\xff', b'\xef\xbb\xbf{}', b'{"x.y":1,"x.y":2}',
            b'{"x.y":{"en":"a","en":"b","ru":"c"}}',
            b'{"core.files":{"en":"a","ru":"b"}}',
            b'{"a.b_c":{"en":"a","ru":"b"},"a_b.c":{"en":"x","ru":"y"}}',
            b'{"x":{"en":"a","ru":"b"}}',
            b'{"x.y":{"en":"a"}}', b'{"x.y":{"en":"a","ru":" "}}',
            b'{"x.y":{"en":"{a}","ru":"{b}"}}',
            b'{"x.y":{"en":"{a","ru":"b"}}',
            b'{"x.y":{"en":"a","ru":"\\u0000"}}',
        ]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.extra.write_bytes(bad)
                loc.generate(self.root, False)
        self.extra.unlink()
        for missing in ("one", "few", "many"):
            data = json.loads(self.core.read_bytes())
            del data["core.files"]["ru"][missing]
            with self.assertRaises(ValueError):
                loc.message(data["core.files"])

    def test_freshness(self):
        loc.generate(self.root, False)
        loc.generate(self.root, True)
        self.core.write_bytes(self.core.read_bytes().replace(b"file\"", b"item\""))
        with self.assertRaises(ValueError):
            loc.generate(self.root, True)
        loc.generate(self.root, False)
        loc.generate(self.root, True)

    def test_bindings(self):
        self.extra.write_text(json.dumps({
            "test.exit": {"en": "Exit", "ru": "Выход"},
            "test.escape": dict.fromkeys(("en", "ru"), '100% $ {{x}} "\\\n{name}'),
        }), encoding="utf-8")
        loc.generate(self.root, False)
        blood = ['namespace picarina', 'test "localized" {',
                 'assert tr_test_exit(.Ru) == "Выход"',
                 r'assert tr_test_escape(.En, "A") == "100% $$ {x} \"\\\nA"']
        rust = ['#[path = "locales/localized.rs"] mod localized;', 'use localized::*;',
                '#[test] fn localized_test() {',
                'assert_eq!(tr_test_exit(UiLang::Ru), "Выход");',
                r'assert_eq!(tr_test_escape(UiLang::En, "A"), "100% $ {x} \"\\\nA");']
        c = ['#include "native/localized.h"', '#include <assert.h>',
             'int main(void) { wchar_t out[128];',
             'assert(!wcscmp(tr_test_exit(PP_LANG_RU), L"Выход"));',
             'assert(tr_test_escape(PP_LANG_EN, L"A", out, 128) > 0);',
             r'assert(!wcscmp(out, L"100% $ {x} \"\\\nA"));',
             'assert(tr_core_files(PP_LANG_RU, 1, L"A", out, 2) == -1 && !out[0]);']
        for lang, groups in {
            "Ru": {"файл": [1, 21, 101], "файла": [2, 4, 22], "файлов": [0, 5, 11, 12, 13, 14, 25, 111, 112, 4294967295]},
            "En": {"file": [1], "files": [0, 2, 21]}
        }.items():
            for word, numbers in groups.items():
                for n in numbers:
                    expected = f"Я: {n} {word}"
                    blood.append(f'assert tr_core_files(.{lang}, {n}u32, "Я") == "{expected}"')
                    rust.append(f'assert_eq!(tr_core_files(UiLang::{lang}, {n}, "Я"), "{expected}");')
                    c.append(f'assert(tr_core_files(PP_LANG_{lang.upper()}, {n}u, L"Я", out, 128) > 0);')
                    c.append(f'assert(!wcscmp(out, L"{expected}"));')
        for path, lines in (("src/tests.blood", blood), ("test.rs", rust), ("test.c", c)):
            (self.root / path).write_text("\n".join(lines + ["}"]), encoding="utf-8")
        (self.root / "package.blood").write_text('Package { name: "picarina" }')
        for command in [
            ["blood", "check"], ["blood", "test"],
            ["rustc", "--edition=2021", "--test", "test.rs", "-o", "rust_test.exe"],
            [str(self.root / "rust_test.exe")],
            ["gcc", "-std=c17", "-Wall", "-Wextra", "-Werror", "-finput-charset=UTF-8",
             "test.c", "-o", "c_test.exe"], [str(self.root / "c_test.exe")]
        ]:
            subprocess.run(command, cwd=self.root, check=True)


if __name__ == "__main__":
    unittest.main()
