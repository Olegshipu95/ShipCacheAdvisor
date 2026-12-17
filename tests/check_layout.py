"""Run from the project root after building ship-cache-advisor."""
import json
from pathlib import Path
import subprocess
import tempfile


def inspect(binary, name, *options, error=None):
    command = ["build/ship-cache-advisor", "inspect", binary, "--type", name, "--json", *options]
    result = subprocess.run(command, capture_output=True, text=True)
    if error:
        assert result.returncode == 1 and error in result.stderr, result
        return
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / "fixture.o"
    subprocess.run(["c++", "-g", "-x", "c++", "-c", "-", "-o", binary], check=True,
                   text=True, input="""
        struct Sample { char a; long long b; char c; } original;
        struct PackedOrder { long long b; char a; char c; } reordered;
        struct Derived : Sample { int extra; } derived;
        struct Outer { int id; Sample nested; } outer;
        struct Buffer { char bytes[80]; } buffer;
        struct __attribute__((packed)) Unaligned { char a; int b; } unaligned;
    """)
    original = inspect(binary, "Sample")
    assert original["padding"] == {"internal": 7, "tail": 7}
    assert original["size"] == 24
    candidate = inspect(binary, "Sample", "--order=b,a,c")
    reference = inspect(binary, "PackedOrder")
    for key in ("size", "padding", "children"):
        assert candidate[key] == reference[key]
    assert candidate["size"] == 16
    nested = inspect(binary, "Outer")["children"][1]["children"][1]
    assert nested["offset"] == 16 and nested["relative_offset"] == 8
    for offset, count in [(0, 1), (16, 1), (32, 2), (48, 2)]:
        report = inspect(binary, "Buffer", "--range=0:48", f"--base-offset={offset}")
        assert report["range"]["lines"]["count"] == count
    array = inspect(binary, "Buffer", "--line-size=32", "--base-offset=31")
    assert array["children"][0]["lines"] == {"first": 0, "last": 3, "count": 4}
    inspect(binary, "Sample", "--order=a,b,a", error="repeated")
    inspect(binary, "Sample", "--order=a,b", error="Missing field")
    inspect(binary, "Sample", "--range=23:2", error="inside the object")
    inspect(binary, "Sample", "--base-offset=64", error="base offset")
    inspect(binary, "Sample", "--line-size=0", error="line size")
    inspect(binary, "Derived", "--base=Sample", "--order=b,a,c", error="preserve its size")
    inspect(binary, "Unaligned", "--order=b,a", error="alignment")
