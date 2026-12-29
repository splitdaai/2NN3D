"""Check the optional Rover worker build in an isolated Chromium profile."""

import os
import sys

from playwright.sync_api import sync_playwright


def check(browser, url, missing):
    page = browser.new_page()
    errors = []
    page.on("pageerror", lambda error: errors.append(str(error)))
    requests = []
    page.on("request", lambda request: requests.append(request.url.split("/")[-1]))
    if missing:
        page.route("**/crate-fine.obj", lambda route: route.fulfill(status=404))

    # The near camera requests a 204-triangle crate. A missing fine page falls back
    # to the 60-triangle one. Record calls made on the context thread only.
    page.add_init_script("""
        window.draws = new Set();
        const gl = WebGL2RenderingContext.prototype;
        for (const name of ['drawElements', 'drawElementsInstanced']) {
            const draw = gl[name];
            gl[name] = function(...args) {
                window.draws.add(args[1]);
                return draw.apply(this, args);
            };
        }
    """)
    try:
        page.goto(url + "?lod=full&lod-frame=0")
        triangles = 60 if missing else 204
        page.wait_for_function("count => draws.has(count)", arg=triangles * 3, timeout=30000)
        assert "nn3d_mesh_worker.js" in requests, requests
        assert requests.count("crate-fine.obj") == 1, requests
        if missing:
            assert requests.count("crate-trim.obj") == 1, requests
            assert not page.evaluate("draws.has(612)")
        assert not errors, errors
        print(f"Streamed {triangles}-triangle page on the main context")
    finally:
        page.close()


def check_cancel(browser, url):
    # Stall a real worker fetch, cancel it, then reuse that worker for another page.
    page = browser.new_page()
    page.route(url, lambda route: route.fulfill(content_type="text/html", body="<html></html>"))
    held = []
    page.route("**/stall.obj", lambda route: held.append(route))
    try:
        page.goto(url)
        with page.expect_request("**/stall.obj"):
            page.evaluate("""
                window.worker = new Worker('nn3d_mesh_worker.js');
                window.results = [];
                worker.onmessage = e => results.push(e.data.indices?.length ?? -1);
                worker.postMessage({path: 'stall.obj', key: ''});
            """)
        page.evaluate("worker.postMessage({cancel: true})")
        page.wait_for_function("results[0] === -1", timeout=5000)
        held.pop().abort()
        page.evaluate("worker.postMessage({path: 'assets/meshes/crate-trim.obj', key: ''})")
        page.wait_for_function("results[1] === 180 * 4", timeout=5000)
        print("Canceled a stalled fetch and reused the worker")
    finally:
        page.close()


if __name__ == "__main__":
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(
            executable_path=os.getenv("CHROMIUM"), args=["--enable-unsafe-swiftshader"]
        )
        try:
            check_cancel(browser, sys.argv[1])
            for failure in [False, True]:
                check(browser, sys.argv[1], failure)
        finally:
            browser.close()
