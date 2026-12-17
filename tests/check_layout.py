"""Run from the project root after building ship-cache-advisor."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def check(condition, message="Regression check failed"):
    if not condition:
        raise AssertionError(message)


def inspect(binary, name, *options, error=None):
    command = [args.advisor, "inspect", binary, "--type", name, "--json", *options]
    result = subprocess.run(command, capture_output=True, text=True)
    if error:
        check(result.returncode == 1 and error in result.stderr, result)
        return result.stderr
    check(result.returncode == 0, result.stderr)
    return json.loads(result.stdout)


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--advisor", default=Path(__file__).resolve().parents[1] / "build/ship-cache-advisor")
parser.add_argument("--compiler", default=os.environ.get("CXX", "c++"))
args = parser.parse_args()
compiler = args.compiler

with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / "fixture.o"
    subprocess.run([compiler, "-g", "-x", "c++", "-c", "-", "-o", binary], check=True,
                   text=True, input="""
        struct Matrix { char a[200][200]; } matrix;
        struct Row { char a[200], b[256]; } row;
        struct Huge { char a[12345678]; char b[23456789]; } huge;
        struct Flexible { long n; char c; char data[]; } flexible;
        struct Zero { int n; int data[0]; } zero;
        struct L { char global; } l;
        long fun() { struct L { long local; }; L m{}; return m.local; }
        long fun2() { struct LocalOnly { long local; }; LocalOnly m{}; return m.local; }
        struct __attribute__((packed)) P { int a; };
        struct M { P p; char c; int i; char d; } m;
        struct Partial { int x; int y __attribute__((packed)); char c; } partial;
        #pragma pack(push,1)
        struct alignas(8) Cap { alignas(8) int i; char c; } cap;
        #pragma pack(pop)
        struct Z { int i; unsigned : 0; char c,d; } z;
        struct Tail { Tail() {} int i; char c; };
        struct V { [[no_unique_address]] Tail b; int i; char c; } v;
        struct Pair { int i,j; };
        union U { Pair copy; long k; };
        struct WithUnion : Pair { U u; } withUnion;
        struct WithArray : Pair { U u[2]; } withArray;
        union alignas(8) UB { unsigned x:3; long y; };
        struct UnionBits { UB b; int i; } ub;
        struct UnionArray { UB b[2]; int i; } ua;
        struct B { B() {} char c; int i; };
        struct D : B { char d; } derivedTail;
        using AliasB = B;
        struct Repeated : B { AliasB copy; } repeated;
        struct RepeatedArray : B { AliasB copies[2]; } repeatedArray;
        struct alignas(4) Simple { int x; };
        struct SimpleArray { Simple items[2]; int n; } simpleArray;
        struct __attribute__((packed, aligned(8))) Packet { int a; short b, c; } packet;
        struct __attribute__((packed, aligned(16))) Packet16 { int a; short b, c; } packet16;
        struct Complex { __complex__ float x; long y; char c; } cx;
        struct ComplexNew { char c; __complex__ float x; long y; } cx2;
        struct X { int a; } globalX;
        namespace ns { struct X { long b; } localX; }
        struct Sample { char a; long long b; char c; } original;
        struct PackedOrder { long long b; char a; char c; } reordered;
        struct Derived : Sample { int extra; } derived;
        struct Outer { int id; Sample nested; } outer;
        struct Buffer { char bytes[80]; } buffer;
        struct alignas(32) Wide { char a; alignas(16) int b; } wide;
        struct alignas(32) WideReordered { alignas(16) int b; char a; } wide2;
        struct __attribute__((packed)) Flat { int a; short b; short c; } flat;
        struct Plain { int a; short b; short c; } plain;
        struct __attribute__((packed)) Unaligned { char a; int b; } unaligned;
    """)
    matrix = inspect(binary, "Matrix")
    check(matrix["children"][0]["size"] == 40000 and matrix["children"][0]["lines"]["count"] == 625)
    check([f["size"] for f in inspect(binary, "Row")["children"]] == [200, 256])
    for name in ("Flexible", "Zero"):
        inspect(binary, name, error="array")
    check(inspect(binary, "::L")["size"] == 1)
    inspect(binary, "::LocalOnly", error="No structure")
    inspect(binary, "X", error="  ::X")
    check(inspect(binary, "U")["union"])
    inspect(binary, "U", "--order=k,copy", error="union")
    check(inspect(binary, "Pair", "--order=j,i")["children"][0]["name"] == "j")
    for name in ("WithUnion", "WithArray"):
        inspect(binary, name, "--base=Pair", "--order=j,i", error="Repeated base type")
    for name in ("UnionBits", "UnionArray"):
        inspect(binary, name, "--order=i,b", error="bit-field")
    inspect(binary, "M", "--order=c,p,d,i", error="Ambiguous packing")
    inspect(binary, "Partial", "--order=c,y,x", error="Ambiguous packing")
    inspect(binary, "Z", "--order=c,d,i", error="Ambiguous")
    inspect(binary, "V", "--order=b,c,i", error="Ambiguous")
    if inspect(binary, "Cap")["children"][0]["alignment"] == 8:
        inspect(binary, "Cap", "--order=c,i", error="Ambiguous packing")
    else:
        check(inspect(binary, "Cap", "--order=c,i", "--assume-ordinary-members")["children"][1]["offset"] == 1)
    built = Path(directory) / "rebuilt.o"
    subprocess.run([compiler, "-g", "-x", "c++", "-c", "-", "-o", built], check=True,
                   text=True, input="""
        struct __attribute__((packed)) P { int a; };
        struct Pair { int j,i; };
        union U { Pair copy; long k; };
        struct WithUnion : Pair { U u; } withUnion;
        struct M { char c; P p; char d; int i; } m;
        struct Z { char c; unsigned : 0; char d; int i; } z;
        struct Tail { Tail() {} int i; char c; };
        struct V { [[no_unique_address]] Tail b; char c; int i; } v;
        struct Partial { char c; int y __attribute__((packed)); int x; } partial;
        #pragma pack(push,1)
        struct alignas(8) Cap { char c; alignas(8) int i; } cap;
        #pragma pack(pop)
    """)
    repeated = inspect(binary, "WithUnion", "--base=Pair", "--order=j,i", "--verify-with", built)
    check(repeated["children"][1]["children"][0]["children"][0]["name"] == "j")
    for name, order, offsets in [("M", "c,p,d,i", [0, 1, 5, 8]), ("Z", "c,d,i", [0, 4, 8]),
                                 ("V", "b,c,i", [0, 5, 8]), ("Partial", "c,y,x", [0, 1, 8]),
                                 ("Cap", "c,i", [0, 1])]:
        result = inspect(binary, name, "--order=" + order, "--verify-with", built, "--base-offset=52")
        check(result["verified_order"] and not result["proposed"])
        check([f["offset"] for f in result["children"]] == offsets)
        check(result["lines"]["count"] == 1)
        inspect(binary, name, "--order=" + order, "--verify-with", binary, error="does not match")
    decimal = inspect(binary, "Buffer", "--line-size=064", "--base-offset=016", "--range=016:33")
    check(decimal["base_offset"] == 16 and decimal["range"]["lines"]["count"] == 2)
    inspect(binary, "Buffer", "--base-offset=-1", error="decimal")
    text = subprocess.check_output([args.advisor, "inspect", binary, "--type=Huge"], text=True)
    check("12345678 23456789" in text)
    inspect(binary, "D", "--base=B", "--order=i,c", error="tail padding")
    inspect(binary, "Repeated", "--base=B", "--order=i,c", error="Repeated base type")
    inspect(binary, "RepeatedArray", "--base=B", "--order=i,c", error="Repeated base type")
    check(inspect(binary, "SimpleArray", "--order=n,items", "--assume-ordinary-members")["children"][1]["offset"] == 4)
    for packet in ("Packet", "Packet16"):
        inspect(binary, packet, "--order=b,a,c", error="Ambiguous packing")
    cx = inspect(binary, "Complex", "--order=c,x,y", "--assume-ordinary-members")
    check(cx["children"] == inspect(binary, "ComplexNew")["children"])
    check(cx["children"][1]["offset"] == 4)
    inspect(binary, "X", error="Ambiguous")
    check(inspect(binary, "::X")["size"] == 4)
    check(inspect(binary, "::ns::X")["size"] == 8)
    original = inspect(binary, "Sample")
    check(original["padding"] == {"internal": 7, "tail": 7})
    check(original["size"] == 24)
    candidate = inspect(binary, "Sample", "--order=b,a,c", "--assume-ordinary-members")
    reference = inspect(binary, "PackedOrder")
    for key in ("size", "padding", "children"):
        check(candidate[key] == reference[key])
    check(candidate["size"] == 16)
    nested = inspect(binary, "Outer")["children"][1]["children"][1]
    check(nested["offset"] == 16 and nested["relative_offset"] == 8)
    for offset, count in [(0, 1), (16, 1), (32, 2), (48, 2)]:
        report = inspect(binary, "Buffer", "--range=0:48", f"--base-offset={offset}")
        check(report["range"]["lines"]["count"] == count)
    array = inspect(binary, "Buffer", "--line-size=32", "--base-offset=31")
    check(array["children"][0]["lines"] == {"first": 0, "last": 3, "count": 4})
    inspect(binary, "Sample", "--order=a,b,a", error="repeated")
    inspect(binary, "Sample", "--order=a,b", error="Missing field")
    inspect(binary, "Sample", "--range=23:2", error="inside the object")
    inspect(binary, "Sample", "--base-offset=64", error="base offset")
    inspect(binary, "Sample", "--line-size=0", error="line size")
    inspect(binary, "Derived", "--base=Sample", "--order=b,a,c", error="preserve its size")
    check(inspect(binary, "Unaligned")["packing"] == "suspected")
    inspect(binary, "Unaligned", "--order=b,a", error="packed")
    for name in ("Plain", "Flat"):
        report = inspect(binary, name)
        check(report["packing"] == "undetermined")
        inspect(binary, name, "--order=b,a,c", error="Ambiguous packing")
        check(inspect(binary, name, "--order=b,c,a", "--assume-ordinary-members")["size"] == 8)
        check(report["alignment_source"] == "inferred_members")
    wide = inspect(binary, "Wide", "--order=b,a", "--assume-ordinary-members")
    check(wide["alignment_source"] == "dwarf_type" and wide["alignment"] == 32)
    check(wide["children"][0]["alignment_source"] == "dwarf_member")
    check(wide["children"][0]["alignment"] == 16)
    check(wide["children"] == inspect(binary, "WideReordered")["children"])
    check(nested["alignment_source"] == "inferred_x86_64")
    check(inspect(binary, "Derived")["children"][0]["fixed"])

    text = subprocess.check_output([args.advisor, "inspect", binary,
                                    "--type=Unaligned"], text=True)
    check("packing=suspected" in text)

    for version in (4, 5):
        subprocess.run([compiler, f"-gdwarf-{version}", "-x", "c++", "-c", "-", "-o", binary],
                       check=True, text=True, input="""
            struct __attribute__((packed)) Crossing { char a; unsigned b:31; } crossing;
            struct alignas(4) Flag { unsigned x:2; };
            using Flags = Flag[2];
            struct Array { Flags fields[2]; int n; } array;
            struct Bits { char prefix; unsigned a:3; unsigned b:9; char end; };
            using Alias = Bits;
            struct Nested { int id; Alias bits; } nested;
        """)
        crossing = inspect(binary, "Crossing")["children"][1]
        check((crossing["bit_offset"], crossing["bit_size"]) == (8, 31))
        inspect(binary, "Array", "--order=n,fields", error="bit-field")
        bits = inspect(binary, "Nested", "--base-offset=58")["children"][1]
        check(bits["alignment_source"] == "unknown")
        check(bits["padding_bits"] == {"internal": 4, "tail": 0})
        check(not bits["overlap"])
        a, b = bits["children"][1:3]
        check((a["bit_offset"], a["bit_size"]) == (40, 3))
        check((b["relative_bit_offset"], b["bit_offset"], b["bit_size"]) == (11, 43, 9))
        check(b["size"] == 2 and b["lines"]["count"] == 2 and b["fixed"])
        inspect(binary, "Nested", "--order=bits,id", error="bit-field")
        text = subprocess.check_output([args.advisor, "inspect", binary,
                                        "--type=Bits"], text=True)
        check("bit_offset=11 bit_size=9" in text and "align=? (unknown)" in text)


    # GCC can put definitions in .debug_types (v4) or .debug_info (v5).
    macros = subprocess.check_output([compiler, "-dM", "-E", "-x", "c++", "-"], input="", text=True)
    if "__GNUC__" in macros or "__clang__" in macros:
        for version in (4, 5):
            subprocess.run([compiler, f"-gdwarf-{version}", "-fdebug-types-section",
                            "-x", "c++", "-", "-o", binary], check=True, text=True, input="""
                struct X { int a; } x;
                namespace ns { struct X { long b; }; }
                using Alias = ns::X;
                struct Y { Alias nested; const Alias arr[3]; } y{};
                int main() {}
            """)
            check(inspect(binary, "::X")["size"] == 4)
            check(inspect(binary, "ns::X")["size"] == 8)
            y = inspect(binary, "Y")["children"]
            check(y[0]["children"][0]["name"] == "b")
            check([field["size"] for field in y] == [8, 24])

    # Keep the unnamed bit-fields in the same declaration slots in both builds.
    declarations = """
        #ifdef REBUILT
        struct End { char a; int c; char b; unsigned long : 0; } end;
        struct Hole { int b; unsigned : 1; int c; char a; } hole;
        using T = float;
        struct AliasSwap { int b; T a; } aliasSwap;
        struct Vec { int y; int x[4]; } vec;
        struct A { float z; };
        struct Q { int b; A x[2]; } q;
        struct B { long b; char a,c; };
        using Matrix = int[3][2];
        struct Shape { int y; Matrix x; } shape;
        #else
        struct End { char a,b; int c; unsigned long : 0; } end;
        struct Hole { char a; unsigned : 1; int b,c; } hole;
        using T = int;
        struct AliasSwap { T a; int b; } aliasSwap;
        struct Vec { int x __attribute__((vector_size(16))); int y; } vec;
        struct A { int a; };
        struct Q { A x[2]; int b; } q;
        struct B { char a; long b; char c; };
        using Matrix = int[2][3];
        struct Shape { Matrix x; int y; } shape;
        #endif
        struct D : B { B xs[2]; } d;
        struct NestedArray : B { B grid[2][3]; } nestedArray;
        void f() { struct Y { int z; }; Y y{}; }
        namespace ns2 { struct Y { long y; }; Y y; }
        #ifdef __clang__
        using V = float __attribute__((ext_vector_type(3)));
        static_assert(sizeof(V) == 16);
        struct Triple { V x; int y; } triple;
        #endif
    """
    for version in (4, 5):
        for output, flags in [(binary, []), (built, ["-DREBUILT"])]:
            subprocess.run([compiler, f"-gdwarf-{version}", *flags, "-x", "c++", "-c",
                            "-", "-o", output], input=declarations, check=True, text=True)
        for name, order, error in [("End", "a,c,b", "trailing zero-width"),
                                   ("Hole", "b,c,a", "hidden bit-field")]:
            options = ["--order=" + order, "--base-offset=52"]
            inspect(binary, name, *options, error=error)
            actual = inspect(binary, name, *options, "--verify-with", built)
            check(actual["verified_order"] and actual["size"] == 16 and actual["lines"]["count"] == 2)
            check([c["offset"] for c in actual["children"]] ==
                  ([0, 4, 8] if name == "End" else [0, 8, 12]))
        for name, order in [("AliasSwap", "b,a"), ("Vec", "y,x"), ("Q", "b,x"), ("Shape", "y,x")]:
            inspect(binary, name, "--order=" + order, "--verify-with", built, error="does not match")
        check(inspect(binary, "Vec")["children"][0]["vector_lanes"] == 4)
        for name, count in [("D", 2), ("NestedArray", 6)]:
            actual = inspect(binary, name, "--base=B", "--order=b,a,c", "--verify-with", built)
            check(actual["verified_order"] and actual["size"] == (count + 1) * 16)
            check(actual["children"][1]["size"] == count * 16)
        message = inspect(binary, "Y", error="Ambiguous")
        check("  ::Y" not in message and "  ::ns2::Y" in message and "local" in message)
        check(inspect(binary, "::ns2::Y")["size"] == 8)
        if "__clang__" in macros:
            x, y = inspect(binary, "Triple")["children"]
            check(x["size"] == 16 and x["vector_lanes"] == 3 and y["offset"] == 16)

    # Resolve declarations without traversing Node* back into Node's fields.
    source = """
        struct F { int a; char b; F() {} };
        struct K { [[no_unique_address]] F f; K() {} };
        struct Inherited : F {};
        #ifdef REBUILT
        using T = float;
        enum E : unsigned { Item = 1 };
        #define MEMBERS(Type) int x; Type p;
        #define NESTED(Type) [[no_unique_address]] Type k; char c[8];
        struct Node { Node *next; char a,b; } node;
        #else
        using T = int;
        enum E : int { Item = 1 };
        #define MEMBERS(Type) Type p; int x;
        #define NESTED(Type) char c[8]; [[no_unique_address]] Type k;
        struct Node { char a; Node *next; char b; } node;
        #endif
        struct M { NESTED(K) } m;
        struct DerivedTail { NESTED(Inherited) } dt;
        struct Ptr { MEMBERS(T*) } ptr;
        struct MultiPtr { MEMBERS(T**) } multi;
        struct Ref { MEMBERS(T&) };
        struct RRef { MEMBERS(T&&) };
        int use(Ref& l, RRef& r) { return l.x + r.x; }
        struct Enum { MEMBERS(E) } e;
        typedef struct { int value; } Foo;
        Foo foo;
        namespace N { using Bar = Foo; Bar bar; }
        typedef union { int value; float f; } Choice;
        Choice choice;
        struct Opaque;
        struct Pointers { void *p; Opaque *q; } pointers;
        struct __attribute__((packed)) Packed { char c; int i; } packed;
    """
    for version in (4, 5):
        for output, flags in [(binary, []), (built, ["-DREBUILT"])]:
            subprocess.run([compiler, "-std=c++20", f"-gdwarf-{version}", *flags,
                            "-x", "c++", "-c", "-", "-o", output],
                           input=source, check=True, text=True)
        for name in ("M", "DerivedTail"):
            opts = ["--order=k,c", "--base-offset=56"]
            inspect(binary, name, *opts, error="reusable member tail")
            proposal = inspect(binary, name, *opts, "--explore")
            check(proposal["requires_verification"] and "tail" in proposal["assumption_reason"])
            actual = inspect(binary, name, *opts, "--verify-with", built)
            field = actual["children"][1]
            check(field["offset"] == 5 and field["lines"]["count"] == 2, actual)
        for name in ("Ptr", "MultiPtr", "Ref", "RRef", "Enum"):
            inspect(binary, name, "--order=x,p", "--verify-with", built, error="does not match")
        check(inspect(binary, "Node", "--order=next,a,b", "--verify-with", built)["size"] == 16)
        check(inspect(binary, "Pointers")["size"] == 16)
        for name in ("Foo", "::Foo", "N::Bar"):
            check(inspect(binary, name)["children"][0]["name"] == "value")
        check(inspect(binary, "Choice")["union"])
        inspect(binary, "Packed", "--order=i,c", "--explore", error="packed")
        inspect(binary, "M", "--explore", error="require --order")
        inspect(binary, "M", "--order=k,c", "--explore", "--verify-with", built, error="only one")
        inspect(binary, "M", "--order=k,c", "--explore", "--assume-ordinary-members", error="only one")

    # Mix ordinary DWARF and type units in a single ELF using the same header.
    header = Path(directory) / "common.h"
    header.write_text("""
        namespace N { struct B { int c; }; }
        namespace Other { struct B { int c; }; }
        struct X { N::B b[2]; N::B *ptr; };
    """)
    for version in (4, 5):
        for output, flags, body in [(binary, [], "X x; int main() {}"),
                                    (built, ["-fdebug-types-section"], "X y;")]:
            subprocess.run([compiler, f"-gdwarf-{version}", *flags, "-include", header,
                            "-x", "c++", "-c", "-", "-o", output],
                           input=body, check=True, text=True)
        mixed = Path(directory) / "mixed"
        subprocess.run([compiler, binary, built, "-o", mixed], check=True)
        ordinary = inspect(binary, "X")
        check(ordinary == inspect(mixed, "X") == inspect(built, "X"))
        check(ordinary["children"][0]["type"] == "N::B[2]")
        check(inspect(binary, "X", "--order=b,ptr", "--verify-with", built)["verified_order"])
        # Types with the same short name must remain distinct in type units.
        changed = header.read_text().replace("N::B b[2]; N::B *ptr;", "Other::B *ptr; N::B b[2];")
        subprocess.run([compiler, f"-gdwarf-{version}", "-fdebug-types-section", "-x", "c++",
                        "-c", "-", "-o", built], input=changed + "X z;", check=True, text=True)
        inspect(binary, "X", "--order=ptr,b", "--verify-with", built, error="does not match")
