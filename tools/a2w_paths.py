"""Tool and download locations for the Python scripts (defaults: tools/paths.json, see env.ps1)."""

import json
import os

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS_DIR)

with open(os.path.join(TOOLS_DIR, "paths.json"), encoding="utf-8") as _f:
    _paths = json.load(_f)

DEVTOOLS = os.environ.get("A2W_DEVTOOLS") or _paths["devtools"]
DL = os.environ.get("A2W_DL") or os.path.join(DEVTOOLS, "dl")
