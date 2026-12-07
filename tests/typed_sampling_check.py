"""Check translated SPIR-V sampled images against the numeric types expected at NVN slots."""
import argparse
import json
from pathlib import Path
from struct import iter_unpack


def instructions(path):
    words = [word for word, in iter_unpack("<I", path.read_bytes())]
    assert len(words) >= 5 and words[0] == 0x07230203, path
    pos = 5
    while pos < len(words):
        count, opcode = divmod(words[pos], 1 << 16)
        assert count and pos + count <= len(words), (path, pos)
        yield opcode, words[pos + 1:pos + count]
        pos += count


def check(shader, expected):
    ops = list(instructions(shader))
    types = {args[0]: (opcode, args) for opcode, args in ops if 21 <= opcode <= 32}
    variables = {args[1]: args[0] for opcode, args in ops if opcode == 59}
    bindings = {args[2]: args[0] for opcode, args in ops if opcode == 71 and args[1] == 33 and args[0] in variables}
    # OpLoad, OpSampledImage and OpImage share the image operand position.
    image_source = {args[1]: args[2] for opcode, args in ops if opcode in (61, 86, 100)}
    bitcasts = {args[2]: args[0] for opcode, args in ops if opcode == 124}

    def scalar_name(type_id):
        opcode, args = types[type_id]
        if opcode == 22:
            return "float"
        assert opcode == 21 and args[1] == 32
        return "sint" if args[2] else "uint"

    def source_id(value):
        while value in image_source:
            value = image_source[value]
        return value

    metadata = json.loads(shader.with_suffix(".res.json").read_text(encoding="utf-8"))
    seen = set()
    for texture in metadata["textures"]:
        base = 0x168 if texture["separate"] else 0x20
        slot = ((texture["handle"] & 0x3fff) * 4 - base) // 8
        if slot not in expected:
            continue
        seen.add(slot)
        variable = bindings[texture["binding"]]
        type_id = variables[variable]
        while types[type_id][0] in (27, 28, 32):  # sampled image, array, pointer
            opcode, args = types[type_id]
            type_id = args[2] if opcode == 32 else args[1]
        opcode, args = types[type_id]
        assert opcode == 25 and scalar_name(args[1]) == expected[slot], (shader, slot)
        if expected[slot] == "float":
            continue
        samples = [args for opcode, args in ops if 87 <= opcode <= 97 and source_id(args[2]) == variable]
        assert samples, (shader, slot, "no integer image operation")
        for result_type, result, *_ in samples:
            opcode, args = types[result_type]
            assert opcode == 23 and args[2] == 4 and scalar_name(args[1]) == expected[slot]
            opcode, args = types[bitcasts[result]]
            assert opcode == 23 and args[2] == 4 and scalar_name(args[1]) == "float"
    assert seen == expected.keys() and seen <= set(metadata["tex_queried"]), (shader, seen, expected)
    print(f"{shader.name}: sampled types and integer result bitcasts verified for slots {sorted(seen)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("shader", type=Path)
    parser.add_argument("slots", nargs="+", help="slot=uint, slot=sint or slot=float")
    args = parser.parse_args()
    check(args.shader, {int(slot): scalar for slot, scalar in (item.split("=") for item in args.slots)})
