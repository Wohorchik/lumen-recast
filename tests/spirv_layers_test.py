"""CPU checks for the Layer trace reader using synthetic SPIR-V instructions."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from spirv_layers import layer_accesses


def instruction(op, *args):
    return (((len(args) + 1) << 16) | op, *args)


def module(*instructions):
    words = [0x07230203, 0x00010500, 0, 32, 0]
    for insn in instructions:
        words.extend(insn)
    return struct.pack(f"<{len(words)}I", *words)


class LayerAccessTest(unittest.TestCase):
    def test_vertex_output_store(self):
        data = module(instruction(15, 0, 1, 0), instruction(71, 10, 11, 9),
                      instruction(59, 2, 10, 3), instruction(62, 10, 12))
        self.assertEqual(layer_accesses(data), ({0}, [(3, False, True)], False))

    def test_fragment_input_load(self):
        data = module(instruction(15, 4, 1, 0), instruction(71, 10, 11, 9),
                      instruction(59, 2, 10, 1), instruction(61, 3, 12, 10))
        self.assertEqual(layer_accesses(data), ({4}, [(1, True, False)], False))

    def test_member_is_reported_separately(self):
        data = module(instruction(72, 5, 1, 11, 9))
        self.assertEqual(layer_accesses(data), (set(), [], True))

    def test_truncated_instruction(self):
        with self.assertRaisesRegex(ValueError, "instruction size"):
            layer_accesses(module(instruction(71, 10, 11, 9))[:-4])


if __name__ == "__main__":
    unittest.main()
