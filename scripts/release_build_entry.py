"""Run upstream packaging only with verified Wi-Fi scan dependencies."""
from pathlib import Path
import subprocess
import sys


def main():
    import esphome
    from apply_esphome_patch import PINNED_VERSION, classify, read_version
    # --check alone would also accept pristine sources, which is insufficient.
    package = Path(esphome.__file__).parent
    if read_version(package) != PINNED_VERSION or classify(package) != "patched":
        raise SystemExit("Release requires the verified scan-ownership patched ESPHome")
    return subprocess.call([sys.executable, "/entrypoint.py", *sys.argv[1:]])


if __name__ == "__main__":
    sys.exit(main())
