#!/usr/bin/env python3
"""Validate WineVerity v0.2 profile JSON contracts under profiles/."""

import glob
import json
import sys
from pathlib import Path

VALID_CATEGORIES = {
    "CAT_LIFECYCLE",
    "CAT_INTERACTION",
    "CAT_NETWORK",
    "CAT_RENDER",
    "CAT_SERVICE",
    "CAT_STRESS",
}
VALID_SEVERITIES = {"P0", "P1", "P2", "P3"}
VALID_SOURCES = {"FIXED", "MANUAL", "AI_PLANNED", "AI_RUNTIME_EXPANDED"}
VALID_INTENSITIES = {"LOW", "HIGH"}
VALID_PLATFORMS = {"WINE", "WINDOWS"}


def validate_all(profiles_dir: Path) -> int:
    paths = sorted(profiles_dir.glob("*.json"))
    if not paths:
        print("ERROR: no profile json files found", file=sys.stderr)
        return 1

    baseline_path = profiles_dir / "baseline_l0.json"
    if not baseline_path.is_file():
        print("ERROR: missing baseline_l0.json", file=sys.stderr)
        return 1

    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    baseline_ids = {c["case_id"] for c in baseline.get("cases", [])}

    global_ids = set()
    errors = []

    for path in paths:
        data = json.loads(path.read_text(encoding="utf-8"))
        if data.get("schema_version") != "0.2":
            errors.append(f"{path}: schema_version must be '0.2'")
        if not data.get("profile_id"):
            errors.append(f"{path}: missing profile_id")

        cases = data.get("cases")
        if not isinstance(cases, list) or not cases:
            errors.append(f"{path}: cases must be a non-empty list")
            continue

        local_ids = {c.get("case_id") for c in cases}
        known_ids = local_ids | baseline_ids
        deps_map = {}

        for idx, case in enumerate(cases):
            cid = case.get("case_id", f"index:{idx}")
            if not isinstance(cid, str) or not cid.strip():
                errors.append(f"{path}#{idx}: missing case_id")
                continue
            if cid in global_ids:
                errors.append(f"{path}/{cid}: duplicate case_id")
            global_ids.add(cid)

            if not isinstance(case.get("name"), str) or not case["name"].strip():
                errors.append(f"{path}/{cid}: missing name")
            if "priority" in case:
                errors.append(f"{path}/{cid}: deprecated field 'priority' must not be used in v0.2")
            if case.get("category_id") not in VALID_CATEGORIES:
                errors.append(f"{path}/{cid}: invalid category_id={case.get('category_id')!r}")
            if case.get("severity") not in VALID_SEVERITIES:
                errors.append(f"{path}/{cid}: invalid severity={case.get('severity')!r}")
            if not isinstance(case.get("required"), bool):
                errors.append(f"{path}/{cid}: required must be boolean")
            if case.get("source") not in VALID_SOURCES:
                errors.append(f"{path}/{cid}: invalid source={case.get('source')!r}")
            if case.get("intensity") not in VALID_INTENSITIES:
                errors.append(f"{path}/{cid}: invalid intensity={case.get('intensity')!r}")

            platforms = case.get("platforms")
            if not isinstance(platforms, list) or not platforms or not set(platforms).issubset(VALID_PLATFORMS):
                errors.append(f"{path}/{cid}: invalid platforms={platforms!r}")

            if not isinstance(case.get("requires"), list):
                errors.append(f"{path}/{cid}: requires must be list")
            if not isinstance(case.get("preconditions"), list):
                errors.append(f"{path}/{cid}: preconditions must be list")

            depends_on = case.get("depends_on")
            if not isinstance(depends_on, list):
                errors.append(f"{path}/{cid}: depends_on must be list")
                deps_map[cid] = []
            else:
                deps_map[cid] = depends_on
                for dep in depends_on:
                    if dep not in known_ids:
                        errors.append(f"{path}/{cid}: unknown dependency {dep!r}")

            if "stress_profile" in case:
                if case.get("intensity") != "HIGH" or case.get("category_id") != "CAT_STRESS":
                    errors.append(f"{path}/{cid}: stress_profile only allowed for HIGH CAT_STRESS cases")

            steps = case.get("steps")
            if not isinstance(steps, list) or not steps:
                errors.append(f"{path}/{cid}: steps must be non-empty list")
                continue

            step_ids = set()
            bound = set()
            has_assertion = False
            for s_idx, step in enumerate(steps):
                sid = step.get("id")
                if not isinstance(sid, str) or not sid.strip():
                    errors.append(f"{path}/{cid}/steps[{s_idx}]: missing step id")
                elif sid in step_ids:
                    errors.append(f"{path}/{cid}/{sid}: duplicate step id")
                else:
                    step_ids.add(sid)

                action = step.get("action")
                if not isinstance(action, str) or not action.strip():
                    errors.append(f"{path}/{cid}/{sid}: missing action")
                elif action.startswith("assert_"):
                    has_assertion = True

                for ref_key in ("target_ref", "token_ref"):
                    if ref_key in step and step[ref_key] not in bound:
                        errors.append(f"{path}/{cid}/{sid}: unbound {ref_key}={step[ref_key]!r}")

                if "bind" in step:
                    bound.add(step["bind"])

            if not has_assertion:
                errors.append(f"{path}/{cid}: case must include at least one assert_* step")

        # Cycle detection within profile + baseline graph
        visiting = set()
        visited = set()

        def dfs(node: str) -> bool:
            if node in visiting:
                return True
            if node in visited:
                return False
            visiting.add(node)
            for nxt in deps_map.get(node, []):
                if dfs(nxt):
                    return True
            visiting.remove(node)
            visited.add(node)
            return False

        for node in deps_map:
            if dfs(node):
                errors.append(f"{path}/{node}: circular dependency detected")

        print(f"CHECKED: {path.name} ({len(cases)} cases)")

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(f"OK: validated {len(paths)} profile files, {len(global_ids)} cases against v0.2 contract")
    return 0


if __name__ == "__main__":
    root = Path(__file__).resolve().parent.parent
    sys.exit(validate_all(root / "profiles"))
