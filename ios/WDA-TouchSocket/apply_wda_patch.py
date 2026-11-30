"""Injects FBTouchSocketServer startup into a fresh clone of appium/WebDriverAgent."""
from pathlib import Path
import shutil
import sys


def main() -> int:
    if len(sys.argv) != 2:
        print("Usage: python apply_wda_patch.py <path-to-WebDriverAgent-repo>")
        return 1

    wda_root = Path(sys.argv[1]).resolve()
    patch_dir = Path(__file__).resolve().parent

    util_dir = wda_root / "WebDriverAgentLib" / "Utilities"
    umbrella_file = wda_root / "WebDriverAgentLib" / "WebDriverAgentLib.h"
    runner_file = wda_root / "WebDriverAgentRunner" / "UITestingUITests.m"
    pbxproj = wda_root / "WebDriverAgent.xcodeproj" / "project.pbxproj"

    if not util_dir.exists() or not umbrella_file.exists() or not runner_file.exists() or not pbxproj.exists():
        print(f"ERROR: Invalid WebDriverAgent directory: {wda_root}")
        return 1

    shutil.copy2(patch_dir / "FBTouchSocketServer.h", util_dir / "FBTouchSocketServer.h")
    shutil.copy2(patch_dir / "FBTouchSocketServer.m", util_dir / "FBTouchSocketServer.m")

    umbrella_src = umbrella_file.read_text(encoding="utf-8")
    if "FBTouchSocketServer.h" not in umbrella_src:
        umbrella_src = umbrella_src.rstrip() + "\n#import <WebDriverAgentLib/FBTouchSocketServer.h>\n"
        umbrella_file.write_text(umbrella_src, encoding="utf-8")

    runner_src = runner_file.read_text(encoding="utf-8")
    if "FBTouchSocketServer.h" not in runner_src:
        import_needle = "#import <WebDriverAgentLib/FBWebServer.h>"
        start_needle = "[webServer startServing];"
        if import_needle not in runner_src or start_needle not in runner_src:
            print("ERROR: Unexpected UITestingUITests.m contents; patch needles missing")
            return 1
        runner_src = runner_src.replace(
            import_needle,
            import_needle + "\n#import <WebDriverAgentLib/FBTouchSocketServer.h>",
            1,
        )
        runner_src = runner_src.replace(
            start_needle,
            "[[FBTouchSocketServer sharedServer] startOnPort:8101];\n  " + start_needle,
            1,
        )
        runner_file.write_text(runner_src, encoding="utf-8")

    print("Successfully patched WebDriverAgent with FBTouchSocketServer (port 8101).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
