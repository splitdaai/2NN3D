"""Exercise the local WebAssembly build of Spaceship in Chromium."""
import argparse
from pathlib import Path

from playwright.sync_api import sync_playwright

ORIGIN = "http://localhost/"
TIMEOUT_MS = 20_000
FILES = {
    "spaceship.html": "text/html",
    "spaceship.js": "text/javascript",
    "spaceship.wasm": "application/wasm",
    "spaceship.data": "application/octet-stream",
}
LAUNCH = r"() => /^2NN3D Spaceship\s+0 m\/s\s+Gates 0\/6$/.test(document.title)"
FIRST_GATE = r"() => /^2NN3D Spaceship\s+[1-9]\d* m\/s\s+Gates 1\/6$/.test(document.title)"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def check_thrust(page):
    canvas = page.locator("#canvas")
    page.wait_for_function(LAUNCH)
    canvas.click()
    page.keyboard.down("w")
    try:
        page.wait_for_function(FIRST_GATE)
    finally:
        page.keyboard.up("w")
    page.keyboard.press("r")
    page.wait_for_function(LAUNCH)


def run(page, directory):
    assets = {ORIGIN + name: name for name in FILES}
    missing = set(FILES)
    errors = []

    def serve(route):
        name = assets.get(route.request.url)
        if name is None:
            route.abort()
            return
        route.fulfill(path=directory / name, content_type=FILES[name])
        missing.discard(name)

    page.route("**/*", serve)
    page.on("pageerror", lambda error: errors.append(str(error)))
    page.goto(ORIGIN + "spaceship.html", wait_until="domcontentloaded")
    check_thrust(page)
    require(not missing, f"Missing flight requests: {sorted(missing)}")
    require(not errors, f"Uncaught browser errors: {errors}")
    print("Local Spaceship loaded, flew through the first gate and reset.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="Directory containing spaceship.html")
    parser.add_argument("--chromium", help="Use a specific Chromium executable")
    args = parser.parse_args()
    for name in FILES:
        if not (args.directory / name).is_file():
            parser.error(f"Missing build file: {args.directory / name}")
    with sync_playwright() as playwright:
        with playwright.chromium.launch(
            executable_path=args.chromium,
            timeout=TIMEOUT_MS,
        ) as app:
            page = app.new_page(locale="en-US")
            page.set_default_timeout(TIMEOUT_MS)
            run(page, args.directory)
