"""What a package can hold. A kind is an entry of a linker set of the firmware (an interface's <NAME>_SET) with a
descriptor. For each kind: how to read the entries from an image, and what of them has to agree with the descriptors.
"""
import struct
import zlib

OWN = "runit"  # the author of what is in runit-esp: it keeps the numbers it has in the firmware


class Device:
    """A device type: SYS_DEVICE_TYPE_DEFINE and device_<id>.json."""

    name = "device"
    set = "sys_device_types"
    define = "SYS_DEVICE_TYPE_DEFINE"
    descriptors = "device_*.json"
    schema = "device.schema.json"

    # The type IDs of packages: over the firmware's own, under the 15 bits an event's module has for a type.
    FIRST, COUNT = 0x4000, 0x3FFF
    OWN_OPS = 0xFF  # SYS_DEVICE_CONTRACT_OWN
    ENTRY = struct.Struct("<HHI")  # sys_device_type_entry_t

    @classmethod
    def number(cls, author, device):
        """The type ID of `author/device`: worked out from the name, so two authors do not take one by chance."""
        return cls.FIRST + zlib.crc32(f"{author}/{device}".encode()) % cls.COUNT

    @staticmethod
    def told(descriptor):
        """The type ID a descriptor names."""
        kind = descriptor.get("type")
        return descriptor.get("type_id", kind.get("id") if isinstance(kind, dict) else None)

    @classmethod
    def read(cls, image, entries):
        """What each device type of an image says about itself, so it is what the board will see: its ID, the size of its
        create struct, its ops {number: (reads, writes, flags)}."""
        filled = {fix.word * 4 - len(image.code) for fix in image.fixes}  # the pointers that are not NULL
        found = []
        for type_id, _, type_at in cls.ENTRY.iter_unpack(entries):
            cfg_size, _, _, _, _, ops_at, op_count = struct.unpack_from("<HHIIIIH", image.consts, type_at)
            ops = {}
            for at in range(ops_at, ops_at + 16 * op_count, 16):  # sys_device_op_t
                op, flags = struct.unpack_from("<H10xB", image.consts, at)
                ops[op] = (at + 4 in filled, at + 8 in filled, flags)
            found.append({"number": type_id, "cfg_size": cfg_size, "ops": ops})
        return found

    @classmethod
    def problems(cls, author, descriptor, found, constants):
        """Where a driver and its descriptor differ."""
        device, number, told = descriptor["id"], found["number"], cls.told(descriptor)
        if author == OWN:
            due = number if number < cls.FIRST else None
        else:
            due = cls.number(author, device)
        if not told == number == due:
            yield (f"the type ID of {author}/{device} is {due:#06x} ({due}): " if due else f"{author} has IDs under "
                   f"{cls.FIRST:#06x}: ") + f"SYS_DEVICE_TYPE_DECLARE has {number:#06x}, the descriptor {told}"
        config = descriptor.get("config", {})
        if config.get("size", 0) != found["cfg_size"]:
            yield f"config.size is {config.get('size', 0)}, the driver's create struct has {found['cfg_size']} bytes"
        end = 0
        for field in sorted(config.get("fields", []), key=lambda f: f.get("offset", 0)):
            if field.get("offset", 0) < end:
                yield f"config field {field['id']} starts inside the one before it"
            end = max(end, field.get("offset", 0) + field.get("size", 0))
        if end > found["cfg_size"]:
            yield f"the config fields end at byte {end}, past the create struct"

        local = constants["SYS_DEVICE_OP_LOCAL"]
        own = {op & 0xFF: sides for op, sides in found["ops"].items() if op >> 8 == cls.OWN_OPS and not sides[2] & local}
        commands = {c["op"]: ("read" in c, "write" in c) for c in descriptor.get("commands", [])}
        for op in sorted(own.keys() | commands.keys()):
            if op not in commands:
                yield f"own op {op:#04x} is not in the descriptor's commands (or mark it SYS_DEVICE_OP_LOCAL)"
            elif op not in own:
                yield f"the descriptor's command {op:#04x} is not an op of the driver"
            elif own[op][:2] != commands[op]:
                sides = [" and ".join(n for n, on in zip(("read", "write"), s) if on) or "nothing"
                         for s in (own[op], commands[op])]
                yield f"own op {op:#04x}: the driver has {sides[0]}, the descriptor {sides[1]}"


class Model:
    """The model of a simulated chip: SIM_MODEL_DEFINE or SIM_PIN_MODEL_DEFINE in sim_<device>.c, for a device type of the package."""

    name = "model"
    set = "sim_models"
    define = "SIM_MODEL_DEFINE"
    ENTRY = struct.Struct("<HHIIIII")  # sim_model_t

    @classmethod
    def read(cls, image, entries):
        return [{"number": row[0]} for row in cls.ENTRY.iter_unpack(entries)]


KINDS = (Device,)
