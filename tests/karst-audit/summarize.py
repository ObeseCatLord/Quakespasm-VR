"""Summarize the retained Karst audit CSVs and flag bad spawn or route probes."""
import csv
import sys
from collections import Counter
from pathlib import Path
from statistics import median


def summarize_spawns(source):
    rows = list(csv.DictReader(source.open()))
    actors = [r for r in rows if r["kind"] in {"1", "2", "3"}]
    failures = [
        r for r in actors
        if not (0 <= int(r["route"]) < 65535) or int(r["overlap"])
        or (r["kind"] != "3" and not int(r["moves"]))
        or (r["kind"] == "2" and not int(r["witnesses"]))
    ]
    pickups = [r for r in rows if r["name"].startswith(("weapon_", "item_"))]
    failures.extend(r for r in pickups if not int(r["witnesses"]))
    num = Counter(r["kind"] for r in actors)
    print(f"{source.name}: {len(set(r['seed'] for r in rows))} seeds, "
          f"{num['1']} primary starts, {num['3']} other starts, "
          f"{num['2']} monsters, {len(pickups)} pickups, {len(failures)} failures")
    for field, subset in [
        ("moves", [r for r in actors if r["kind"] in {"1", "2"}]),
        ("witnesses", [r for r in actors if r["kind"] == "2"]),
        ("witnesses", pickups),
    ]:
        print(f"  {subset[0]['name']} minimum {field}: {min(int(r[field]) for r in subset)}")
    print(f"  Pickup boxes intersecting terrain: {sum(int(r['overlap']) for r in pickups)}")
    for failure in failures:
        print(failure)
    return not failures


def main(root):
    result = summarize_spawns(root / "listen-spawns.csv")
    result &= summarize_spawns(root / "dedicated-spawns.csv")
    cases = list(csv.DictReader((root / "routes.csv").open()))
    print(f"{len(cases)} route cases")
    result &= len(cases) == 240 and all(int(row["missing"]) == 0 for row in cases)
    measures = list(csv.DictReader((root / "geometry.csv").open()))
    result &= len(measures) == 80
    for field in list(measures[0])[2:]:
        data = [float(r[field]) for r in measures]
        print(f"{field}: {min(data):g}, {median(data):g}, {max(data):g}")
    return 0 if result else 1


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1])))
