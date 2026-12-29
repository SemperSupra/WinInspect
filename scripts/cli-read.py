"""Correlate the installed CLI with the fixture, without printing desktop content."""
from pathlib import Path
import json
import subprocess
import sys

cli, receipt = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])
hwnd, pid = map(int, receipt.read_text().split())
for command in (["health"], ["top"], ["info", hex(hwnd)]):
    run = subprocess.run([cli, *command, "--pipe", "wininspectd", "--json"],
                         capture_output=True, timeout=12)
    if run.returncode:
        raise RuntimeError("CLI failed: " + command[0])
    reply = json.loads(run.stdout)
    if reply.get("id") != "cli-1" or reply.get("ok") is not True:
        raise RuntimeError("CLI correlation")
    result = reply["result"]
    if command[0] == "top":
        if not isinstance(result, list) or sum(int(w["hwnd"], 0) == hwnd for w in result) != 1:
            raise RuntimeError("CLI sample not unique")
    elif command[0] == "info":
        if (int(result["hwnd"], 0) != hwnd or result["pid"] != pid
                or result["title"] != "WinInspect sample 73"):
            raise RuntimeError("CLI sample mismatch")
    elif not isinstance(result, dict):
        raise RuntimeError("CLI health missing")
    print("PASS installed CLI", command[0])
