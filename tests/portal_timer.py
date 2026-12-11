"""Run the real idle-timer script in headless Chrome with a simulated node and clock."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--chrome", default="google-chrome")
    args = parser.parse_args()
    source = (HERE.parent / "PortalAdminForm.h").read_text()
    start = source.index("(function setupIdleTimer()")
    end = source.index("\n})();", start) + len("\n})();")
    fixture = (HERE / "portal_timer.html").read_text().replace(
        "/* TIMER_SOURCE */", json.dumps(source[start:end])
    )
    with tempfile.TemporaryDirectory() as work:
        page = Path(work) / "timer.html"
        page.write_text(fixture)
        result = subprocess.run(
            [args.chrome, "--headless", "--disable-gpu",
             "--disable-background-networking", "--no-first-run",
             "--user-data-dir=" + str(Path(work) / "chrome"), "--virtual-time-budget=3000",
             "--dump-dom", page.as_uri()], capture_output=True, text=True, timeout=60, check=True
        )
    match = re.search(r'<pre id="result">([^<]+)</pre>', result.stdout)
    if not match or not match[1].startswith("PASS "):
        raise SystemExit(match[1] if match else "No browser test result")
    print(match[1] + " browser timer checks")


if __name__ == "__main__":
    main()
