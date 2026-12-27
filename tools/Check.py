"""Build Picarina and run independent development checks in parallel."""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
import subprocess
import sys
import tempfile
from time import monotonic

ROOT = Path(__file__).resolve().parents[1]
PS = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File"]


def run(command):
    start = monotonic()
    result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
    return result, monotonic() - start


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "dist/check/picarina.exe")
    args = parser.parse_args()
    start = monotonic()
    failed = []
    with tempfile.TemporaryDirectory() as work:
        checks = {
            "Build": [*PS, "tools/Build.ps1", "-Output", args.output.resolve()],
            "Blood": ["blood", "test"],
            "Session": [*PS, "tools/SessionTests.ps1", "-Work", work],
            "Localization": [sys.executable, "tools/LocalizeTests.py"],
        }
        with ThreadPoolExecutor(max_workers=len(checks)) as pool:
            tasks = {pool.submit(run, cmd): name for name, cmd in checks.items()}
            for task in as_completed(tasks):
                name = tasks[task]
                try:
                    result, elapsed = task.result()
                    if result.stdout:
                        print(result.stdout.decode(errors="replace").rstrip(), flush=True)
                    result.check_returncode()
                    print(f"{name} passed in {elapsed:.1f}s", flush=True)
                except (OSError, subprocess.CalledProcessError) as error:
                    print(f"{name} failed: {error}", file=sys.stderr)
                    failed.append(name)
    print(f"Total {monotonic() - start:.1f}s")
    if failed:
        sys.exit("Failed: " + ", ".join(failed))


if __name__ == "__main__":
    main()
