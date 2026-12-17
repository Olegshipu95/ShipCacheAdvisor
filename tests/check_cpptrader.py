"""Compare the two CppTrader builds with GDB and check the chapter 3 permutation."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
EXPERIMENT = ROOT.parent / "ShipMEM/CppTrader/temp/order-layout-01"
BINARY = "cpptrader-performance-market_manager"
ORDER = ("StopPrice,Quantity,ExecutedQuantity,Slippage,TrailingDistance,TrailingStep,"
         "TimeInForce,Id,SymbolId,Type,Side,Price,LeavesQuantity,MaxVisibleQuantity")


def inspect(advisor, binary, name, *options):
    output = subprocess.check_output(
        [advisor, "inspect", binary, "--type", name, "--json", *options], text=True)
    return json.loads(output)


def leaves(node, prefix=""):
    for child in node["children"]:
        path = prefix if child["kind"] == "base" else prefix + child["name"]
        if "children" in child:
            yield from leaves(child, path + "." if child["kind"] != "base" else path)
        else:
            yield path, child


# Independent chapter 3 references, in bytes. Check the complete set of paths
# before using the report to construct GDB expressions.
SIZES = {"Order": 96, "OrderNode": 120, "LevelNode": 104}
ORDER_OFFSETS = {
    "Id": (0, 56), "SymbolId": (8, 64), "Type": (12, 68), "Side": (13, 69),
    "Price": (16, 72), "StopPrice": (24, 0), "Quantity": (32, 8),
    "ExecutedQuantity": (40, 16), "LeavesQuantity": (48, 80),
    "TimeInForce": (56, 48), "MaxVisibleQuantity": (64, 88),
    "Slippage": (72, 24), "TrailingDistance": (80, 32), "TrailingStep": (88, 40),
}
LEVEL_OFFSETS = {
    "Type": 0, "Price": 8, "TotalVolume": 16, "HiddenVolume": 24, "VisibleVolume": 32,
    "Orders": 40, "parent": 48, "left": 56, "right": 64, "balance": 72,
    "OrderList._size": 80, "OrderList._front": 88, "OrderList._back": 96,
}


LIST = "CppCommon::List<CppTrader::Matching::OrderNode>"
TREE = ("CppCommon::BinTreeAVL<CppTrader::Matching::LevelNode, "
        "std::__1::less<CppTrader::Matching::LevelNode> >")
# Direct child kind, name, type, byte offset, size and member names.
HIERARCHY = {
    "OrderNode": [
        ("base", "<base>", "CppTrader::Matching::Order", 0, 96, set(ORDER_OFFSETS)),
        ("base", "<base>", LIST + "::Node", 96, 16, {"next", "prev"}),
        ("field", "Level", "CppTrader::Matching::LevelNode *", 112, 8, set()),
    ],
    "LevelNode": [
        ("base", "<base>", "CppTrader::Matching::Level", 0, 48,
         {"Type", "Price", "TotalVolume", "HiddenVolume", "VisibleVolume", "Orders"}),
        ("base", "<base>", TREE + "::Node", 48, 32, {"parent", "left", "right", "balance"}),
        ("field", "OrderList", LIST, 80, 24, {"_size", "_front", "_back"}),
    ],
}


def check_reference(record, name, reordered, proposed=False):
    if record["proposed"] is not proposed or record["offset"] or record["relative_offset"]:
        raise ValueError(f"Unexpected origin or offset for {name}")
    if name in HIERARCHY:
        actual = [(c["kind"], c["name"], c["type"], c["offset"], c["size"],
                   {f["name"] for f in c.get("children", [])}) for c in record["children"]]
        if actual != HIERARCHY[name]:
            raise ValueError(f"Unexpected hierarchy for {name}: {actual}")
    for child in record["children"]:
        if child["relative_offset"] != child["offset"]:
            raise ValueError(f"Invalid direct offset for {child['name']}")
        for field in child.get("children", []):
            if field["relative_offset"] + child["offset"] != field["offset"]:
                raise ValueError(f"Invalid relative offset for {field['name']}")
    if record["type"] != "CppTrader::Matching::" + name or record["size"] != SIZES[name]:
        raise ValueError(f"Unexpected type or size for {name}")
    if name == "LevelNode":
        expected = LEVEL_OFFSETS
    else:
        expected = {key: pair[int(reordered)] for key, pair in ORDER_OFFSETS.items()}
        if name == "OrderNode":
            expected.update(next=96, prev=104, Level=112)
    actual = [(path, field["offset"]) for path, field in leaves(record)]
    if len(actual) != len(expected) or dict(actual) != expected:
        raise ValueError(f"{name}: expected {expected}, got {actual}")


def check_gdb(binary, record, reordered=False, gdb="gdb"):
    name = record["type"]
    check_reference(record, name.split("::")[-1], reordered)
    checks = [(f"sizeof({name})", record["size"])]
    for path, field in leaves(record):
        expr = f"(({name}*)0)->{path}"
        checks.append((f"(long)&{expr}", field["offset"]))
        checks.append((f"sizeof({expr})", field["size"]))
    command = [gdb, "-nx", "-batch", binary]
    for expr, _ in checks:
        command.extend(["-ex", "p/d " + expr])
    output = subprocess.check_output(command, text=True)
    answers = re.findall(r"^\$\d+ = (\d+)$", output, re.MULTILINE)
    if len(answers) != len(checks):
        raise RuntimeError(f"Incomplete GDB output for {name}: {output}")
    for (expr, expected), actual in zip(checks, answers):
        if int(actual) != expected:
            raise ValueError(f"{expr}: GDB={actual}, advisor={expected}")
    print(f"{binary.parent.name} {name}: {len(checks)} GDB checks passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--advisor", type=Path, default=ROOT / "build/ship-cache-advisor")
    parser.add_argument("--baseline", type=Path, default=EXPERIMENT / "baseline" / BINARY)
    parser.add_argument("--reorder", type=Path, default=EXPERIMENT / "reorder" / BINARY)
    parser.add_argument("--gdb", default="gdb")
    args = parser.parse_args()
    if args.baseline.samefile(args.reorder):
        parser.error("Baseline and reorder must be distinct binaries")
    for binary, reordered in [(args.baseline, False), (args.reorder, True)]:
        for name in SIZES:
            record = inspect(args.advisor, binary, "CppTrader::Matching::" + name)
            if record["type"] != "CppTrader::Matching::" + name:
                raise ValueError(f"Unexpected result for {name}")
            check_gdb(binary, record, reordered, args.gdb)
    proposed = inspect(args.advisor, args.baseline, "OrderNode",
                       "--base=CppTrader::Matching::Order", "--order=" + ORDER,
                       "--assume-ordinary-members")
    compiled = inspect(args.advisor, args.reorder, "OrderNode")
    check_reference(proposed, "OrderNode", True, proposed=True)
    check_reference(compiled, "OrderNode", True)
    if proposed.pop("assumed_ordinary_members") is not True:
        raise ValueError("Missing model assumption")
    proposed.pop("proposed")
    compiled.pop("proposed")
    if proposed != compiled:
        raise ValueError("Predicted OrderNode differs from the reordered binary")
    print("Predicted OrderNode matches the compiled permutation")
    verified = inspect(args.advisor, args.baseline, "OrderNode",
                       "--base=CppTrader::Matching::Order", "--order=" + ORDER,
                       "--verify-with", args.reorder)
    check_reference(verified, "OrderNode", True)
    if verified.pop("verified_order") is not True:
        raise ValueError("Missing verification flag")
    verified.pop("proposed")
    if verified != compiled:
        raise ValueError("Verified OrderNode differs from the reordered binary")

    # Guard the checker against false positives even under python -O.
    for key in ("size", "relative_offset", "proposed"):
        damaged = deepcopy(proposed)
        damaged["proposed"] = True
        if key == "proposed":
            damaged[key] = False
        else:
            damaged["children"][0][key] = 1
        try:
            check_reference(damaged, "OrderNode", True, proposed=True)
        except ValueError:
            continue
        raise ValueError(f"Checker accepted incorrect {key}")


if __name__ == "__main__":
    main()
