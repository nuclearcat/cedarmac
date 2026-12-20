#!/usr/bin/env python3
"""Compare the published CVE register with local copies of advisory lists."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
CVE = r"\bCVE-[0-9]{4}-[0-9]{4,}\b"
ROW = re.compile(rf"\| \[({CVE})\]\(https://[^ )]+\) \| [^|]+ \| [^|]+ \|")


def source_ids(path):
    text = path.read_text(encoding="utf-8")
    if path.suffix.lower() == ".json":
        # GitHub repository advisory descriptions may mention unrelated CVEs.
        records = json.loads(text)
        if not isinstance(records, list):
            raise ValueError(f"{path}: expected a GitHub advisory array")
        ids = set()
        for entry in records:
            name = entry.get("cve_id") if isinstance(entry, dict) else None
            if not isinstance(name, str) or not re.fullmatch(CVE, name):
                raise ValueError(f"{path}: advisory without a valid cve_id")
            ids.add(name)
    else:
        ids = set(re.findall(CVE, text))
    if not ids:
        raise ValueError(f"{path}: no CVE IDs found")
    return ids


def register_ids():
    register = (ROOT / "docs/cve-status.md").read_text(encoding="utf-8")
    summary = (ROOT / "SECURITY.md").read_text(encoding="utf-8")
    totals = {}
    for heading, count in re.findall(
        r"^\| \[([^]]+)\]\(docs/cve-status\.md#[^)]+\) \| ([0-9]+) \|", summary, re.M
    ):
        if heading in totals:
            raise ValueError(f"duplicate summary category: {heading}")
        totals[heading] = int(count)
    counts = Counter()
    ids = set()
    category = None
    for number, line in enumerate(register.splitlines(), start=1):
        if line.startswith("## "):
            category = line[3:]
        elif line.startswith("| [CVE-") or re.search(CVE, line):
            match = ROW.fullmatch(line)
            if not match or category not in totals:
                raise ValueError(f"invalid CVE row or category at line {number}")
            name = match[1]
            if name in ids:
                raise ValueError(f"duplicate register entry: {name}")
            ids.add(name)
            counts[category] += 1
    if not ids or dict(counts) != totals:
        raise ValueError(f"SECURITY.md counts {totals} disagree with register {dict(counts)}")
    if f"| **Total distinct IDs** | | **{len(ids)}** |" not in register:
        raise ValueError(f"expected {len(ids)} distinct IDs in the source table")
    return ids


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sources", nargs="+", type=Path, help="CVE text or advisory JSON")
    parser.add_argument("--exact", action="store_true", help="require equal ID sets")
    args = parser.parse_args()
    try:
        recorded = register_ids()
        expected = set().union(*(source_ids(path) for path in args.sources))
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    if expected - recorded:
        parser.error("missing from register: " + ", ".join(sorted(expected - recorded)))
    if args.exact and recorded - expected:
        parser.error("missing from sources: " + ", ".join(sorted(recorded - expected)))
    print(f"All {len(expected)} source IDs accounted for in {len(recorded)} register rows.")


if __name__ == "__main__":
    main()
