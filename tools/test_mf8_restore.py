#!/usr/bin/env python3
"""Static guard for the MF8-only rollback package.

Run from the VCFG repository root:
    python tools/tests/test_mf8_restore.py
"""
from pathlib import Path
import re
import sys

p = Path("plugin/shaders/mf8.ll")
if not p.is_file():
    sys.exit("FAIL: plugin/shaders/mf8.ll not found; run from repository root.")

s = p.read_text(encoding="utf-8")
checks = {
    "AMDGPU compute entry point": r"define amdgpu_cs void @main",
    "reads raw ME1 field FT (+0x180)": r"i64 384",
    "writes final motion field F (+0x100)": r"i64 256",
    "reads foreground key buffer GK (+0x150)": r"i64 336",
    "reads camera/global-motion data from misc": r"i64 288",
    "keeps foreground own-vector bias": r"foreground bonus for the own vector",
    "keeps anchor protection": r"8\.5 anchor penalty",
    "keeps candidate SAD comparison": r"define internal i32 @bsad",
    "keeps neighbor smoothness term": r"define internal i32 @nterm",
    "keeps 64-lane workgroup ABI": r'"amdgpu-flat-work-group-size"="64,64"',
}
failed = []
for label, pattern in checks.items():
    ok = re.search(pattern, s) is not None
    print(("PASS" if ok else "FAIL") + ": " + label)
    if not ok:
        failed.append(label)

if len(s.splitlines()) < 400:
    failed.append("shader unexpectedly short; likely the stripped V2 MF8")
    print("FAIL: shader length guard (expected original full MF8)")
else:
    print("PASS: shader length guard")

if failed:
    sys.exit(1)
print("mf8_restore_static: PASS")
