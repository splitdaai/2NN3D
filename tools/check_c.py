"""Check the mechanical C rules and include boundaries in AGENTS.md."""

import re
import sys
from pathlib import Path, PurePosixPath

import tree_sitter_c
from tree_sitter import Language, Parser, Query, QueryCursor

ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIRS = ("src", "include", "examples", "tests", "tools")
MAX_COLUMNS = 100
MAX_LINES = 40
MAX_PARAMETERS = 4

C = Language(tree_sitter_c.language())
PARSER = Parser(C)
# Parse unpreprocessed C so both sides of platform guards are checked on every host.
ITEMS = Query(C, """
    (preproc_include) @include
    (function_definition) @definition
    (declaration declarator: [(function_declarator) (pointer_declarator)]) @prototype
""")

SOCKET_HEADERS = {
    "sys/socket.h", "sys/un.h", "arpa/inet.h", "netinet/in.h", "netinet/tcp.h",
    "netdb.h", "sys/poll.h", "poll.h", "winsock.h", "winsock2.h", "ws2tcpip.h",
    "emscripten/websocket.h",
}
GL_HEADER = Path("src/gfx/gl.h")


def include_error(path, node):
    header = node.child_by_field_name("path")
    if header is None or header.type not in ("string_literal", "system_lib_string"):
        return "use a literal include so its owner can be checked"
    header_path = PurePosixPath(header.text[1:-1].decode().replace("\\", "/").lower())
    name = str(header_path)
    parts = header_path.parts
    if not parts:
        return "empty include"
    layer = path.parts[:2]
    if path.parts[0] in ("src", "include") and "examples" in parts:
        return "engine code cannot include an example"
    if layer == ("src", "core") and {"platform", "net", "gfx"}.intersection(parts[:-1]):
        return "core cannot include private platform, network or graphics headers"
    if name in SOCKET_HEADERS and layer != ("src", "net"):
        return f"{name} belongs in src/net"
    if re.match(r"sdl\d*(/|_|\.)", name) and layer != ("src", "platform"):
        return f"{name} belongs in src/platform"
    if header.text == b'"gl.h"' or name == "emscripten/html5_webgl.h":
        if layer != ("src", "gfx"):
            return "OpenGL belongs in src/gfx"
    elif parts[-1] == "gl.h" or re.match(r"(gl|gles\d*|opengl|opengles|egl)/", name):
        if path != GL_HEADER:
            return f"include {name} only through {GL_HEADER}"
    return None


def is_static(node):
    return any(child.type == "storage_class_specifier" and child.text == b"static"
               for child in node.named_children)


def has_contract(node):
    comment = node.prev_named_sibling
    if comment is None or comment.type != "comment":
        return False
    previous = comment.prev_named_sibling
    if previous and previous.end_point.row == comment.start_point.row:
        return False
    return (comment.end_point.row + 1 == node.start_point.row
            and bool(comment.text.strip(b"/* \t\r\n")))


def branch_path(node):
    """Record the side taken at each enclosing conditional, keyed by its source offset."""
    path = {}
    while (parent := node.parent) is not None:
        # Tree-sitter nests each #elif under the preceding directive's alternative.
        if parent.type in ("preproc_if", "preproc_ifdef", "preproc_elif"):
            path[parent.start_byte] = node == parent.child_by_field_name("alternative")
        node = parent
    return path


def can_coexist(left, right):
    """Only opposite sides of the same directive are known to be mutually exclusive."""
    return all(right.get(offset, side) == side for offset, side in left.items())


def function_errors(items):
    definitions = []
    prototypes = {}
    functions = items.get("prototype", []) + items.get("definition", [])
    for node in sorted(functions, key=lambda n: n.start_byte):
        line = node.start_point.row + 1
        path = branch_path(node)
        if node.type == "function_definition":
            definitions.append(path)
        declarator = node.child_by_field_name("declarator")
        while declarator.type == "pointer_declarator":
            declarator = declarator.child_by_field_name("declarator")
        if declarator.type != "function_declarator":
            continue
        identifier = declarator.child_by_field_name("declarator")
        if identifier.type != "identifier":  # A function pointer, not a function.
            continue
        name = identifier.text.decode()
        params = declarator.child_by_field_name("parameters")
        count = sum(p.type in ("parameter_declaration", "variadic_parameter")
                    for p in params.named_children)
        if count > MAX_PARAMETERS:
            yield line, f"{name} has {count} parameters (maximum {MAX_PARAMETERS})"
        if node.type == "declaration":
            if is_static(node):
                prototypes.setdefault(name, []).append(path)
                if any(can_coexist(path, earlier) for earlier in definitions):
                    yield line, f"move the {name} prototype before the first definition"
                if not has_contract(node):
                    yield line, f"add a contract comment above the {name} prototype"
            continue
        length = node.end_point.row - node.start_point.row + 1
        if length > MAX_LINES:
            yield line, f"{name} spans {length} lines (maximum {MAX_LINES})"
        if is_static(node) and not any(can_coexist(path, p) for p in prototypes.get(name, ())):
            yield line, f"missing static prototype for {name}"


def check_source(path, source, game_names):
    engine = path.parts[0] in ("src", "include")
    for number, line in enumerate(source.splitlines(), 1):
        if "\t" in line:
            yield number, "use spaces instead of tabs"
        if len(line) > MAX_COLUMNS:
            yield number, f"{len(line)} columns (maximum {MAX_COLUMNS})"
        if engine:
            lower = line.lower()
            if "examples/" in lower and not line.lstrip().startswith("#"):
                yield number, "example path in engine code"
            for name in game_names:
                if name in lower:
                    yield number, f"game-specific name '{name}' in engine code"
    tree = PARSER.parse(source.encode())
    items = QueryCursor(ITEMS).captures(tree.root_node)
    for node in items.get("include", []):
        error = include_error(path, node)
        if error:
            yield node.start_point.row + 1, error
    yield from function_errors(items)


def main():
    games = {p.parent.name.lower() for p in (ROOT / "examples").glob("*/CMakeLists.txt")}
    names = sorted(games | {"rover", "demo", "crate"})
    failed = False
    for directory in SOURCE_DIRS:
        for file in sorted((ROOT / directory).rglob("*.[ch]")):
            path = file.relative_to(ROOT)
            for line, message in sorted(check_source(path, file.read_text(), names)):
                print(f"{path}:{line}: {message}", file=sys.stderr)
                failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
