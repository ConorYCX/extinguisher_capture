from __future__ import annotations

import argparse
import json
from pathlib import Path

from .recognize import recognize_gauge_from_file


def main() -> int:
    parser = argparse.ArgumentParser(description="Run the deploy-compatible gauge, green zone and needle workflow")
    parser.add_argument("images", nargs="+", type=Path)
    args = parser.parse_args()
    for image in args.images:
        print(json.dumps({"image": str(image), **recognize_gauge_from_file(image)}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
