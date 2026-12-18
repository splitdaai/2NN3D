"""Positive and negative cases for the C source checks."""

import unittest
from pathlib import Path

from check_c import check_source


def errors(text, path="src/core/unit.c"):
    return sorted(check_source(Path(path), text, ("rover", "crate", "demo")))


class SourceChecks(unittest.TestCase):
    def test_width(self):
        self.assertEqual(errors("//" + "a" * 98), [])
        self.assertEqual(errors("\n//" + "a" * 99), [(2, "101 columns (maximum 100)")])
        self.assertIn("spaces", errors("\t")[0][1])

    def test_length(self):
        start = 'void run(void)\n{\n    const char *end = "}";\n'
        self.assertEqual(errors(start + "    /* } */\n" * 36 + "}"), [])
        self.assertEqual(errors(start + "    /* } */\n" * 37 + "}"),
                         [(1, "run spans 41 lines (maximum 40)")])

    def test_parameters(self):
        args = "int a, int b,\n int c, void (*call)(int, int)"
        self.assertEqual(errors(f"int *run({args});", "include/nn3d/unit.h"), [])
        for body in (";", "\n{\n    return 0;\n}"):
            self.assertEqual(errors(f"int *run({args}, int extra){body}"),
                             [(1, "run has 5 parameters (maximum 4)")])

    def test_contracts(self):
        prototype = "static const char *read_name(void);\n"
        definition = "static const char *read_name(void)\n{\n    return 0;\n}\n"
        documented = "/* Borrow the name. */\n" + prototype
        self.assertEqual(errors(documented + definition), [])
        self.assertIn("missing static", errors(definition)[0][1])
        self.assertIn("contract", errors(prototype + definition)[0][1])
        self.assertIn("contract", errors("int a; // trailing\n" + prototype)[0][1])
        self.assertIn("before the first", errors("void f(void) {}\n" + documented)[0][1])

    def test_platform_stubs_before_native_prototypes(self):
        source = """\
#ifdef __EMSCRIPTEN__
void run(void) {}
#else
/* Read the next input. */
static int read_input(void);
static int read_input(void) { return 0; }
void run(void) { read_input(); }
#endif
"""
        self.assertEqual(errors(source), [])

    def test_nested_alternatives(self):
        source = """\
#ifndef DISABLED
#if FIRST
void run(void) {}
#elif SECOND
/* Read the fallback input. */
static int read_input(void);
static int read_input(void) { return 0; }
#elif THIRD
void run(void) {}
#else
/* Read the default input. */
static int read_input(void);
static int read_input(void) { return 1; }
#endif
#else
/* Report that input is disabled. */
static int read_input(void);
static int read_input(void) { return 0; }
#endif
"""
        self.assertEqual(errors(source), [])

    def test_late_prototypes_on_compatible_paths(self):
        definition = "void run(void) {}\n"
        prototype = "/* Read the input. */\nstatic int read_input(void);\n"
        for before, between, after in (
            ("#if A\n", "", "#endif\n"),
            ("", "#if A\n", "#endif\n"),
            ("#if A\n", "#endif\n", ""),
            ("#if A\n", "#endif\n#if B\n", "#endif\n"),
            ("#if A\n", "#if B\n", "#endif\n#endif\n"),
            ("#if A\n#elif B\n", "", "#else\n#endif\n"),
            ("#if A\n#if B\n", "#endif\n", "#else\n#endif\n"),
        ):
            with self.subTest(before=before, between=between, after=after):
                prefix = before + definition + between
                message = "move the read_input prototype before the first definition"
                self.assertEqual(errors(prefix + prototype + after),
                                 [(prefix.count("\n") + 2, message)])

    def test_prototypes_cannot_cross_alternatives(self):
        prototype = "/* Read the input. */\nstatic int read_input(void);\n"
        definition = "static int read_input(void) { return 0; }\n"
        split = "#if A\n" + prototype + "#else\n" + definition + "#endif\n"
        self.assertEqual(errors(split), [(5, "missing static prototype for read_input")])
        shared = prototype + "#if A\n" + definition + "#else\n" + definition + "#endif\n"
        self.assertEqual(errors(shared), [])

    def test_other_rules_still_apply_in_alternatives(self):
        source = "#if A\nvoid run(void) {}\n#else\nstatic int f(int,int,int,int,int);\n#endif\n"
        self.assertEqual(errors(source), [
            (4, "add a contract comment above the f prototype"),
            (4, "f has 5 parameters (maximum 4)"),
        ])

    def test_header_owners(self):
        for header, owner in (
            ("SDL3/SDL.h", "src/platform/app.c"),
            ("GL/glcorearb.h", "src/gfx/gl.h"),
            ("GLES3/gl3.h", "src/gfx/gl.h"),
            ("OpenGL/gl3.h", "src/gfx/gl.h"),
            ("emscripten/html5_webgl.h", "src/gfx/render.c"),
            ("sys/socket.h", "src/net/native.h"),
            ("winsock2.h", "src/net/native.h"),
            ("emscripten/websocket.h", "src/net/browser.c"),
        ):
            with self.subTest(header=header):
                code = f"#ifdef OTHER\n# include <{header}>\n#endif\n"
                self.assertEqual(errors(code, owner), [])
                for other in ("src/core/unit.c", "include/nn3d/unit.h", "examples/game/app.c"):
                    self.assertEqual(errors(code, other)[0][0], 2)
        self.assertTrue(errors("#include <GL/gl.h>\n", "src/gfx/render.c"))
        self.assertEqual(errors('#include "gl.h"\n', "src/gfx/render.c"), [])
        self.assertTrue(errors('#include "../gfx/gl.h"\n'))
        self.assertTrue(errors('#include "../platform/device.h"\n'))
        self.assertTrue(errors("#include HEADER\n"))
        self.assertEqual(errors("/* #include <sys/socket.h> */"), [])

    def test_engine_independence(self):
        self.assertTrue(errors('#include "../../examples/another/game.h"\n'))
        for token in ("ROVER", "crate", "Demo", "examples/another/model.glb"):
            code = f'const char *file = "{token}";'
            self.assertTrue(errors(code, "include/nn3d/unit.h"))
            self.assertEqual(errors(code, "examples/rover/game.c"), [])


if __name__ == "__main__":
    unittest.main()
