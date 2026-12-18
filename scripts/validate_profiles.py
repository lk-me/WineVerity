#!/usr/bin/env python3
"""Validate WineVerity v0.2 profile JSON contracts against the shared ActionRegistry."""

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


def is_strict_int(val) -> bool:
    return isinstance(val, int) and not isinstance(val, bool)


def validate_step_against_registry(path: Path, cid: str, sid: str, step: dict,
                                   actions: dict, valid_keys: set, errors: list) -> bool:
    action = step.get("action")
    if not isinstance(action, str) or not action.strip():
        errors.append(f"{path}/{cid}/{sid}/steps.action: missing action")
        return False

    spec = actions.get(action)
    if spec is None:
        errors.append(f"{path}/{cid}/{sid}/steps.action: unregistered action {action!r} not in ActionRegistry")
        return False

    params_schema = spec.get("params", {})
    ok = True

    for key in step:
        if key in ("id", "action"):
            continue
        if key not in params_schema:
            errors.append(f"{path}/{cid}/{sid}/steps.{key}: unknown parameter {key!r} for action {action!r}")
            ok = False

    for pname, ps in params_schema.items():
        if pname not in step:
            if ps.get("required", False):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: missing required parameter {pname!r}")
                ok = False
            continue

        val = step[pname]
        ptype = ps.get("type")
        if ptype == "string":
            if not isinstance(val, str):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be string")
                ok = False
            else:
                if ps.get("non_empty") and not val.strip():
                    errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be non-empty string")
                    ok = False
                enum_vals = ps.get("enum")
                if enum_vals and val not in enum_vals:
                    errors.append(f"{path}/{cid}/{sid}/steps.{pname}: value {val!r} must be one of {enum_vals}")
                    ok = False
        elif ptype == "int":
            if not is_strict_int(val):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be integer")
                ok = False
            else:
                if "min" in ps and val < ps["min"]:
                    errors.append(f"{path}/{cid}/{sid}/steps.{pname}: {val} < min {ps['min']}")
                    ok = False
                if "max" in ps and val > ps["max"]:
                    errors.append(f"{path}/{cid}/{sid}/steps.{pname}: {val} > max {ps['max']}")
                    ok = False
        elif ptype == "double":
            if isinstance(val, bool) or not isinstance(val, (int, float)):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be number")
                ok = False
            else:
                if "min" in ps and val < ps["min"]:
                    errors.append(f"{path}/{cid}/{sid}/steps.{pname}: {val} < min {ps['min']}")
                    ok = False
                if "max" in ps and val > ps["max"]:
                    errors.append(f"{path}/{cid}/{sid}/steps.{pname}: {val} > max {ps['max']}")
                    ok = False
        elif ptype == "int_array":
            if not isinstance(val, list):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be array of integers")
                ok = False
            elif ps.get("non_empty") and not val:
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must not be empty")
                ok = False
            else:
                for idx, item in enumerate(val):
                    if not is_strict_int(item):
                        errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{idx}]: entry must be integer")
                        ok = False
        elif ptype == "bool":
            if not isinstance(val, bool):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be boolean")
                ok = False
        elif ptype == "string_array":
            if not isinstance(val, list):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be array of strings")
                ok = False
            elif ps.get("non_empty") and not val:
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must not be empty")
                ok = False
            else:
                for idx, s in enumerate(val):
                    if not isinstance(s, str) or not s.strip():
                        errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{idx}]: entry must be non-empty string")
                        ok = False
        elif ptype == "object_array":
            if not isinstance(val, list):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be array of objects")
                ok = False
            elif ps.get("non_empty") and not val:
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must not be empty")
                ok = False
            else:
                for idx, obj in enumerate(val):
                    if not isinstance(obj, dict) or not obj:
                        errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{idx}]: entry must be non-empty object")
                        ok = False
        elif ptype == "key_array":
            if not isinstance(val, list):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be array of key names")
                ok = False
            elif ps.get("non_empty") and not val:
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must not be empty")
                ok = False
            else:
                for idx, k in enumerate(val):
                    if not isinstance(k, str) or not k.strip():
                        errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{idx}]: key must be non-empty string")
                        ok = False
                    elif valid_keys and k not in valid_keys:
                        errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{idx}]: unknown key name {k!r}")
                        ok = False
        elif ptype == "combo_array":
            if not isinstance(val, list):
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must be array of key combos")
                ok = False
            elif ps.get("non_empty") and not val:
                errors.append(f"{path}/{cid}/{sid}/steps.{pname}: must not be empty")
                ok = False
            else:
                for c_idx, combo in enumerate(val):
                    if not isinstance(combo, list) or not combo:
                        errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{c_idx}]: combo must be non-empty key array")
                        ok = False
                        continue
                    for k_idx, k in enumerate(combo):
                        if not isinstance(k, str) or not k.strip():
                            errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{c_idx}][{k_idx}]: key must be non-empty string")
                            ok = False
                        elif valid_keys and k not in valid_keys:
                            errors.append(f"{path}/{cid}/{sid}/steps.{pname}[{c_idx}][{k_idx}]: unknown key name {k!r}")
                            ok = False

    return ok


def validate_all(profiles_dir: Path) -> int:
    registry_path = profiles_dir / "action_registry.json"
    if not registry_path.is_file():
        print("ERROR: missing action_registry.json", file=sys.stderr)
        return 1

    registry = json.loads(registry_path.read_text(encoding="utf-8"))
    if registry.get("schema_version") != "0.2" or not isinstance(registry.get("actions"), dict) or not registry["actions"]:
        print("ERROR: invalid action_registry.json", file=sys.stderr)
        return 1
    valid_keys = set(registry.get("valid_keys", []))
    actions = registry["actions"]

    non_profile_meta = {
        "action_registry.json",
        "requirements.json",
        "regression_manifest.json",
        "stress_recipe.json",
        "stress_result.json",
        "wine_tests.json",
    }
    root_paths = sorted(p for p in profiles_dir.glob("*.json") if p.name not in non_profile_meta)
    app_paths = (
        sorted(p for p in (profiles_dir / "apps").rglob("*.json") if p.name not in non_profile_meta)
        if (profiles_dir / "apps").is_dir()
        else []
    )
    paths = root_paths + app_paths
    if not paths:
        print("ERROR: no profile json files found", file=sys.stderr)
        return 1

    baseline_path = profiles_dir / "baseline_l0.json"
    if not baseline_path.is_file():
        print("ERROR: missing baseline_l0.json", file=sys.stderr)
        return 1

    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    baseline_ids = {c["case_id"] for c in baseline.get("cases", [])}

    # Index root profile case IDs so app-level profiles using "extends" can reference/override parent cases
    profile_case_ids = {}
    for rp in root_paths:
        rdata = json.loads(rp.read_text(encoding="utf-8"))
        pid = rdata.get("profile_id")
        if pid:
            profile_case_ids[pid] = {c.get("case_id") for c in rdata.get("cases", []) if c.get("case_id")}

    global_ids = set()
    errors = []

    for path in paths:
        data = json.loads(path.read_text(encoding="utf-8"))
        if data.get("schema_version") != "0.2":
            errors.append(f"{path}: schema_version must be '0.2'")
        if not data.get("profile_id"):
            errors.append(f"{path}: missing profile_id")

        extends_id = data.get("extends")
        parent_ids = set()
        if extends_id is not None:
            if not isinstance(extends_id, str) or extends_id not in profile_case_ids:
                errors.append(f"{path}: unknown extends profile_id={extends_id!r}")
            else:
                parent_ids = profile_case_ids[extends_id]

        cases = data.get("cases")
        if not isinstance(cases, list) or not cases:
            errors.append(f"{path}: cases must be a non-empty list")
            continue

        local_ids = {c.get("case_id") for c in cases}
        known_ids = local_ids | baseline_ids | parent_ids
        deps_map = {}

        for idx, case in enumerate(cases):
            cid = case.get("case_id", f"index:{idx}")
            if not isinstance(cid, str) or not cid.strip():
                errors.append(f"{path}#{idx}: missing case_id")
                continue
            if cid in global_ids and cid not in parent_ids:
                errors.append(f"{path}/{cid}: duplicate case_id")
            if extends_id is None:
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
                if not isinstance(step, dict):
                    errors.append(f"{path}/{cid}/steps[{s_idx}]: step entry must be object")
                    continue
                sid = step.get("id")
                if not isinstance(sid, str) or not sid.strip():
                    errors.append(f"{path}/{cid}/steps[{s_idx}]: missing step id")
                    sid_label = f"#{s_idx}"
                elif sid in step_ids:
                    errors.append(f"{path}/{cid}/{sid}: duplicate step id")
                    sid_label = sid
                else:
                    step_ids.add(sid)
                    sid_label = sid

                step_ok = validate_step_against_registry(path, cid, sid_label, step, actions, valid_keys, errors)
                action = step.get("action")
                if step_ok and isinstance(action, str) and actions.get(action, {}).get("is_assertion", False):
                    has_assertion = True

                for ref_key in ("target_ref", "token_ref", "baseline_ref"):
                    if ref_key in step and step[ref_key] not in bound:
                        errors.append(f"{path}/{cid}/{sid_label}/steps.{ref_key}: unbound {ref_key}={step[ref_key]!r}")

                if "bind" in step and isinstance(step["bind"], str) and step["bind"].strip():
                    bound.add(step["bind"].strip())

            if not has_assertion:
                errors.append(f"{path}/{cid}/steps: case must include at least one registered assertion step")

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

    print(f"OK: validated {len(paths)} profile files, {len(global_ids)} cases against ActionRegistry ({len(actions)} actions)")
    return 0


if __name__ == "__main__":
    root = Path(__file__).resolve().parent.parent
    sys.exit(validate_all(root / "profiles"))
