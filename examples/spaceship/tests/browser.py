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


def frames(page, count=3):
    page.evaluate("""async n => {
        while (n-- > 0) await new Promise(requestAnimationFrame);
    }""", count)


def check_preview(page):
    # Keep the simulation clock stationary while the browser continues to draw.
    canvas = page.locator("#canvas")
    page.evaluate("() => { const now = performance.now(); performance.now = () => now; }")
    try:
        canvas.hover()
        frames(page)
        before = canvas.screenshot()
        page.mouse.down()
        try:
            frames(page)
            require(canvas.screenshot() == before, "Stationary press moved the ship")
            box = canvas.bounding_box()
            page.mouse.move(box["x"] + 0.6 * box["width"], box["y"] + 0.5 * box["height"])
            frames(page)
            require(canvas.screenshot() != before, "Mouse look waited for a fixed tick")
        finally:
            page.mouse.up()
    finally:
        page.evaluate("delete performance.now")
    page.keyboard.press("r")
    frames(page)
    require(page.title().endswith("Gates 0/6"), "Preview advanced the gates")


def check_focus(page):
    page.keyboard.down("Shift")
    try:
        page.wait_for_function(r"() => /[1-9]\d+ m\/s/.test(document.title)")
        page.evaluate("window.dispatchEvent(new Event('blur'))")
        frames(page)
        paused = page.title()
        # Simulate tab events separately so focus can return before visibility.
        page.evaluate("""() => {
            Object.defineProperty(document, 'hidden', {value:true, configurable:true});
            Object.defineProperty(document, 'visibilityState', {value:'hidden', configurable:true});
            document.dispatchEvent(new Event('visibilitychange'));
            window.dispatchEvent(new Event('focus'));
        }""")
        page.keyboard.press("r")
        frames(page, 5)
        require(page.title() == paused, "Input or flight advanced in a hidden tab")
        page.evaluate("""() => {
            delete document.hidden;
            delete document.visibilityState;
            document.dispatchEvent(new Event('visibilitychange'));
        }""")
        speed = int(paused.split()[2])
        page.wait_for_function(r"n => +document.title.match(/(\d+) m\/s/)[1] < n", arg=speed)
    finally:
        page.keyboard.up("Shift")
    page.keyboard.press("r")
    page.wait_for_function(LAUNCH)


def interrupt_graphics(page):
    page.evaluate("""() => {
        const gl = document.querySelector('#canvas').getContext('webgl2');
        window.loss = gl.getExtension('WEBGL_lose_context');
        window.loss.loseContext();
    }""")
    notice = page.get_by_role("button", name="Reload game")
    notice.wait_for(state="visible")
    return notice


def check_restore(page):
    # Two losses must resume the same flight, without a page reload or held thrust.
    for _ in range(2):
        notice = interrupt_graphics(page)
        paused = page.title()
        speed = int(paused.split()[2])
        page.keyboard.press("r")
        frames(page)
        require(page.title() == paused, "The flight changed during graphics loss")
        page.evaluate("window.loss.restoreContext()")
        notice.wait_for(state="detached")
        frames(page)
        page.wait_for_function(r"n => +document.title.match(/(\d+) m\/s/)[1] < n", arg=speed)
        require(page.title().endswith("Gates 1/6"), "Restoration discarded gate progress")
        # Scan the central column for the blue hull. A blank canvas cannot pass.
        page.wait_for_function("""() => {
            const c = document.querySelector('#canvas'), gl = c.getContext('webgl2');
            const column = new Uint8Array(c.height * 4);
            gl.readPixels(c.width >> 1, 0, 1, c.height, gl.RGBA, gl.UNSIGNED_BYTE, column);
            if (gl.getError() || gl.isContextLost()) throw Error('Bad restored context');
            let hull = 0;
            for (let i = 0; i < column.length; i += 4)
                if (column[i+2] > 100 && column[i+2] > column[i]+50) hull++;
            return hull > 5;
        }""")


def check_thrust(page):
    canvas = page.locator("#canvas")
    page.wait_for_function(LAUNCH)
    canvas.click()
    check_preview(page)
    check_focus(page)
    page.keyboard.down("w")
    try:
        page.wait_for_function(FIRST_GATE)
        check_restore(page)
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
    interrupt_graphics(page).click()
    page.wait_for_function("() => !window.loss")
    page.wait_for_function(LAUNCH)
    require(not missing, f"Missing flight requests: {sorted(missing)}")
    require(not errors, f"Uncaught browser errors: {errors}")
    print("Passed tickless look, tab suspension, first gate, two WebGL restores, reset and reload.")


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
