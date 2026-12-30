"""Read-only loopback browser exercise with disposable test credentials."""
from contextlib import ExitStack
from pathlib import Path
import hashlib
import secrets
import socket
import subprocess
import tempfile
import time
from urllib.request import build_opener, ProxyHandler
from urllib.error import HTTPError, URLError

from playwright.sync_api import sync_playwright


def require(condition, stage):
    if not condition:
        raise RuntimeError(stage)


def exercise(root, stack):
    def start(name, pin, *args):
        path = (Path("stage") / name).resolve(strict=True)
        require(hashlib.sha256(path.read_bytes()).hexdigest() == pin, "digest")
        proc = subprocess.Popen([path, *args], cwd=root, stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL)
        def stop():
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=10)
        stack.callback(stop)
        return proc

    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        port = reserve.getsockname()[1]
    origin = f"http://127.0.0.1:{port}"
    token = secrets.token_hex(32)
    sample = start("sample.exe", "31398d17ed84a2f2d57928508cc7f53eb4f1c069933a4cf83948f297cb151ff0")
    daemon = start("wininspectd.exe", "0d60cefc6c3f05a094c9a36ea92509ed15f980a30f4f911ba4bd3c3df420e0eb",
                   "--no-config", "--headless", "--read-only", "--no-clipboard",
                   "--no-discovery", "--no-mdns", "--bind", "127.0.0.1", "--ipv4",
                   "--port", "0", "--http-port", str(port), "--http-token", token)
    print("PASS both pinned programs", flush=True)
    opener = build_opener(ProxyHandler({}))
    for _ in range(30):
        require(sample.poll() is None and daemon.poll() is None, "early exit")
        try:
            with opener.open(origin + "/dashboard", timeout=2):
                raise RuntimeError("anonymous dashboard accepted")
        except HTTPError as exc:
            require(exc.code == 401, "anonymous response " + str(exc.code))
            if (root / "owner.txt").is_file():
                break
        except URLError:
            pass
        time.sleep(.25)
    else:
        raise RuntimeError("startup")
    hwnd, pid = map(int, (root / "owner.txt").read_text().split())
    require(hwnd > 0 and pid == sample.pid, "sample receipt")
    print("PASS unauthenticated request refused", flush=True)
    with sync_playwright() as pw:
        browser = pw.chromium.launch(channel="chrome", headless=True)
        page = browser.new_page(service_workers="block")
        page.set_default_timeout(8000)
        admitted = True
        def local(route):
            if not route.request.url.startswith(origin + "/") or route.request.method != "GET":
                return route.abort()
            headers = dict(route.request.headers)
            if admitted:
                headers["authorization"] = "Bearer " + token
            route.continue_(headers=headers)
        page.route("**/*", local)
        reply = page.goto(origin + "/dashboard")
        require(reply.status == 200 and page.url == origin + "/dashboard", "navigation")
        print("PASS real dashboard navigation", flush=True)

        def activate(button, output):
            page.locator(button).focus()
            page.keyboard.press("Enter")
            page.wait_for_function("id => document.querySelector(id).getAttribute('aria-disabled') === 'false'", arg=button)
            return page.locator(output).get_attribute("data-empty") == "false"

        for lang, width in [("en", 1280), ("de", 320), ("th", 320)]:
            page.set_viewport_size({"width":width, "height":760})
            page.select_option("#language", lang)
            require(page.locator("html").get_attribute("lang") == lang, "language")
            require(activate("#refresh", "#identity"), "health and identity")
            require(activate("#list", "#windows"), "window list")
            rows = page.locator("#windowList code").all_text_contents()
            require(sum(int(row, 0) == hwnd for row in rows) == 1, "sample count")
            require(page.evaluate("document.documentElement.scrollWidth <= innerWidth"), "layout")
            print("PASS live identity and owned handle", lang, width, flush=True)
        admitted = False
        with page.expect_response(origin + "/api/v1/windows") as response:
            require(not activate("#list", "#windows"), "stale response")
        require(response.value.status == 401 and page.locator("#windowList li").count() == 0,
                "denied list not cleared")
        admitted = True
        require(activate("#list", "#windows"), "recovery")
        require(sum(int(row, 0) == hwnd for row in page.locator("#windowList code").all_text_contents()) == 1,
                "recovery sample count")
        require(sample.poll() is None and daemon.poll() is None, "premature exit")
        browser.close()
        print("PASS denial clears results and recovery restores sample")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work, ExitStack() as cleanup:
        exercise(Path(work), cleanup)
    print("PASS fixture cleanup")
