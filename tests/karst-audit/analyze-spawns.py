"""Feed live engine positions into the offline movement and visibility checks."""
import csv
import json
import subprocess
import sys
from pathlib import Path


def main(log, binary):
    rows = [json.loads(line[6:]) for line in log.read_text().splitlines() if line.startswith("PROBE ")]
    if not rows:
        raise SystemExit("No Karst engine probes found")
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow("kind_record seed id kind name route overlap moves witnesses".split())
    for row in rows:
        if row.get("error") or row["match"] is False:
            raise SystemExit(f"Seed {row['seed']} failed to load or sync")
        roster = row["entries"]
        if sum(entry["target"] for entry in roster) != 2:
            raise SystemExit(f"Seed {row['seed']} did not spawn both targets")
        lines = []
        for entry in roster:
            name = entry["name"]
            primary = (entry["id"] == 1 if row["match"] is not None else name == "info_player_start")
            kind = 1 if primary else 2 if name.startswith("monster_") else 3 if name.startswith("info_player") else 4
            mins, maxs = entry["mins"], entry["maxs"]
            if name.startswith("info_player"):
                mins, maxs = [-16, -16, -24], [16, 16, 32]
            if kind == 2 and (not entry["flags"] & 512 or entry["health"] <= 0 or not entry["solid"]):
                raise SystemExit(f"Seed {row['seed']} contains a monster that failed to settle: {name}")
            lines.append(" ".join(map(str, [entry["id"], kind, name, *entry["origin"], *mins, *maxs])))
        result = subprocess.check_output([binary, "spawns", str(row["seed"])], input="\n".join(lines), text=True)
        sys.stdout.write(result)


if __name__ == "__main__":
    main(Path(sys.argv[1]), sys.argv[2])
