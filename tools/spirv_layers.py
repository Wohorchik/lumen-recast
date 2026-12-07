"""Match 32^3 draw trace IDs to cached SPIR-V and report direct Layer accesses."""
import argparse
from hashlib import sha256
from pathlib import Path
from struct import iter_unpack


def layer_accesses(data):
    if len(data) % 4:
        raise ValueError("SPIR-V length is not a multiple of four")
    words = [word for word, in iter_unpack("<I", data)]
    if len(words) < 5 or words[0] != 0x07230203:
        raise ValueError("invalid little-endian SPIR-V header")
    stages, decorated, loads, stores = set(), set(), set(), set()
    variables = {}
    member_layer = False
    pos = 5
    while pos < len(words):
        count, op = divmod(words[pos], 1 << 16)
        if not count or pos + count > len(words):
            raise ValueError("invalid instruction size")
        args = words[pos + 1:pos + count]
        if op == 15:  # OpEntryPoint
            stages.add(args[0])
        elif op == 59:  # OpVariable: type, result, storage class
            variables[args[1]] = args[2]
        elif op == 61:  # OpLoad: type, result, pointer
            loads.add(args[2])
        elif op == 62:  # OpStore: pointer, object
            stores.add(args[0])
        elif op == 71 and args[1:] == [11, 9]:  # OpDecorate BuiltIn Layer
            decorated.add(args[0])
        elif op == 72 and args[2:] == [11, 9]:  # OpMemberDecorate BuiltIn Layer
            member_layer = True
        pos += count
    return stages, [(variables.get(v), v in loads, v in stores) for v in sorted(decorated)], member_layer


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache", type=Path, help="directory containing cached .spv files")
    parser.add_argument("ids", nargs="*", help="optional hexadecimal 'vs spv' or 'fs spv' IDs")
    args = parser.parse_args()
    requested = {f"{int(value, 16):016x}" for value in args.ids}
    matched = set()
    stage_names = {0: "vertex", 1: "tess control", 2: "tess eval", 3: "geometry", 4: "fragment", 5: "compute"}
    storage_names = {1: "input", 3: "output"}
    for path in sorted(args.cache.glob("*.spv")):
        data = path.read_bytes()
        shader_id = f"{int.from_bytes(sha256(data).digest()[:8], 'little'):016x}"
        if requested and shader_id not in requested:
            continue
        stages, accesses, member = layer_accesses(data)
        if not requested and not (accesses or member):
            continue
        matched.add(shader_id)
        names = ", ".join(stage_names.get(stage, str(stage)) for stage in sorted(stages))
        uses = [f"{storage_names.get(storage, storage)} load={load} store={store}"
                for storage, load, store in accesses]
        if member:
            uses.append("struct member (accesses not traced)")
        print(f"{shader_id} {names}: {'; '.join(uses) or 'no Layer decoration'} [{path.name}]")
    if requested - matched:
        parser.exit(1, f"IDs absent from cache: {', '.join(sorted(requested - matched))}\n")


if __name__ == "__main__":
    main()
