"""Compare every five-field permutation against compiled sizeof and offsetof."""
import argparse
from collections import Counter
import itertools
import json
from pathlib import Path
import subprocess
import tempfile


FIELDS = {"a": "char", "b": "long", "c": "char", "d": "int", "e": "short"}


def compile_reference(compiler, binary, orders):
    source = ["#include <stddef.h>", "#include <stdio.h>"]
    measurements = []
    for index, order in enumerate(orders):
        fields = " ".join(f"{FIELDS[name]} {name};" for name in order)
        source.append(f"struct R{index} {{ {fields} }} r{index};")
        offsets = ", ".join(f"offsetof(R{index}, {name})" for name in order)
        measurements.append(f'printf("%zu %zu %zu %zu %zu %zu\\n", sizeof(R{index}), {offsets});')
    source.extend(["int main() {", *measurements, "}"])
    subprocess.run([compiler, "-g", "-x", "c++", "-", "-o", binary],
                   input="\n".join(source), text=True, check=True)
    rows = subprocess.check_output([binary], text=True).splitlines()
    if len(rows) != len(orders):
        raise ValueError("Incomplete compiler reference")
    return [list(map(int, row.split())) for row in rows]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--advisor", required=True)
    args = parser.parse_args()
    orders = list(itertools.permutations(FIELDS))
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory) / "reference"
        reference = compile_reference(args.compiler, binary, orders)
        counts = Counter(row[0] for row in reference)
        if counts != {16: 16, 24: 92, 32: 12} or reference[0][0] != 32:
            raise ValueError(f"Unexpected reference distribution for x86-64: {counts}")
        strict_count = 0
        for order, expected in zip(orders, reference):
            cmd = [args.advisor, "inspect", binary, "--type=R0", "--json", "--order=" + ",".join(order)]
            strict = subprocess.run(cmd, text=True, capture_output=True)
            if strict.returncode == 0:
                strict_count += 1
            elif strict.returncode != 1 or "Ambiguous" not in strict.stderr:
                raise ValueError(f"{order}: unexpected strict failure: {strict.stderr}")
            for flag in ("", "--explore", "--assume-ordinary-members"):
                if not flag and strict.returncode:
                    continue
                output = subprocess.check_output([*cmd, flag], text=True) if flag else strict.stdout
                data = json.loads(output)
                children = data["children"]
                result = [data["size"], *(field["offset"] for field in children)]
                if result != expected or tuple(c["name"] for c in children) != order or not data["proposed"]:
                    raise ValueError(f"{flag} {order}: expected {expected}, got {result}")
                if flag == "--explore":
                    conditional = bool(strict.returncode)
                    if (data["model_mode"] != "explore" or
                            data["requires_verification"] is not conditional or
                            bool(data.get("assumption_reason")) != conditional or
                            data.get("assumed_ordinary_members", False) is not conditional):
                        raise ValueError(f"{order}: inconsistent exploration status")
        if not 0 < strict_count < len(orders):
            raise ValueError(f"Unexpected strict coverage: {strict_count}")
        print(f"Strict {strict_count}/120, explore 120/120, ordinary 120/120. "
              f"Sizes {dict(counts)}, smaller layouts {counts[16] + counts[24]}")


if __name__ == "__main__":
    main()
