"""What the C says of the VM's block types: the numbers and state sizes the block descriptors are published with."""
import re

from _common import COMPONENTS_DIR, read, rel, sources
from _structs import struct_sizes

DEVICE_OP_BLOCK = "VM_BLK_DEVICE_OP"  # runs the blocks with `integration: device`
BLOCK_TYPE_H = COMPONENTS_DIR / "vm" / "vm_core" / "block" / "vm_block.h"
BLOCK_TYPE_RE = re.compile(r"VM_(DEVICE_BLOCK|BLOCK_TYPE)_DEFINE\s*\(\s*(VM_BLK_\w+)\s*,\s*(\d+)\s*,(.*?)\);", re.DOTALL)
STATE_LEN_RE = re.compile(r"\.state_len\s*=\s*(?:sizeof\s*\(\s*(\w+)\s*\)|(\d+))")


def block_numbers():
    """({VM_BLK_<ID>: number}, VM_BLOCK_TYPES_MAX): the number of every block type a source defines, the limit of vm_block.h."""
    numbers = {}
    for path in sources(".c"):
        numbers.update({name: int(value) for _, name, value, _ in BLOCK_TYPE_RE.findall(read(path))})
    limit = re.search(r"#define\s+VM_BLOCK_TYPES_MAX\s+(\d+)", read(BLOCK_TYPE_H))
    return numbers, int(limit.group(1)) if limit else 64


def state_lengths():
    """({VM_BLK_<ID>: bytes}, problems): the `.state_len` of every block type, 0 when it names none; a device block's
    is the engine's state."""
    sizes, lengths, problems = struct_sizes(), {}, []
    for path in sources(".c"):
        for kind, macro, _, body in BLOCK_TYPE_RE.findall(read(path)):
            if kind == "DEVICE_BLOCK":
                body = ".state_len = sizeof(vm_block_device_data_t)"
            found = STATE_LEN_RE.search(body)
            if found is None:
                lengths[macro] = 0
            elif found.group(2):
                lengths[macro] = int(found.group(2))
            elif found.group(1) in sizes:
                lengths[macro] = sizes[found.group(1)]
            else:
                problems.append(f"{rel(path)}: {macro}: .state_len is sizeof({found.group(1)}), which no _Static_assert pins to a number")
    return lengths, problems
