"""What the C says of the ops: the tables of the contracts, the modules and the drivers (cmd_table.h), the sides that are
registered, the module each table belongs to, and the drivers' type IDs."""
import re
from functools import lru_cache
from typing import NamedTuple

from _common import fail, rel, sources
from _structs import code
from generate_enums import evaluate

TABLE_RE = re.compile(r"^#define[ \t]+(\w+)_OPERATIONS\(X, P\)((?:[^\n]*\\\n)*[^\n]*)", re.MULTILINE)
ROW_RE = re.compile(r"X\(P,\s*(\w+),\s*(\w+),\s*(\w+),\s*(\w+),\s*([^()]*)\)")
ENTRY_RE = re.compile(r"\b(?:OP|ROUTER)_ENTRY(_R|_W)?\((\w+),\s*(OP_\w+)\)")
CONTRACT_RE = re.compile(r"^SYS_DEVICE_CONTRACT_DECLARE\((\w+),\s*(MODULE_ID_\w+)\)", re.MULTILINE)
ROUTER_RE = re.compile(r"^ROUTER_MODULE_REGISTER\((MODULE_ID_\w+),", re.MULTILINE)
TYPE_RE = re.compile(r"^SYS_DEVICE_TYPE_DECLARE\((\w+),\s*(0x[0-9a-fA-F]+)\)", re.MULTILINE)

SIDES = {"": ("read", "write"), "_R": ("read",), "_W": ("write",)}


class Op(NamedTuple):
    """A row of a table: X(P, OP_NAME, number, key, value, flags)."""
    table: str
    number: int
    key: str    # the C type a read takes
    value: str  # the C type a write takes and a read answers
    local: bool  # SYS_DEVICE_OP_LOCAL: for C only, refused as a command
    path: str


@lru_cache(maxsize=None)
def ops():
    """{P_OP_NAME: Op} of every op table under components/."""
    found = {}
    for path in sources(".h", ".c"):
        for table, body in TABLE_RE.findall(code(path)):
            rows = ROW_RE.findall(body.replace("\\\n", " "))
            if len(rows) != body.count("X(P,"):
                fail(f"{rel(path)}: {table}_OPERATIONS: cannot read every row")
            for name, number, key, value, flags in rows:
                found[f"{table}_{name}"] = Op(table, int(number, 0), key, value, "SYS_DEVICE_OP_LOCAL" in flags, rel(path))
    return found


@lru_cache(maxsize=None)
def sides():
    """{P_OP_NAME: {"read", "write"}}: the sides a module's router or any driver has a handler for."""
    found = {}
    for path in sources(".h", ".c"):
        for symbol, has in entries(code(path)).items():
            found.setdefault(symbol, set()).update(has)
    return found


def entries(text):
    """{P_OP_NAME: {"read", "write"}} of the entries in one text."""
    found = {}
    for kind, table, name in ENTRY_RE.findall(text):
        found.setdefault(f"{table}_{name}", set()).update(SIDES[kind])
    return found


@lru_cache(maxsize=None)
def table_modules():
    """{P: MODULE_ID_<NAME>}: the contract a table is of, or the module whose router serves it. A driver's own has none."""
    found = {}
    for path in sources(".h", ".c"):
        text = code(path)
        found.update(CONTRACT_RE.findall(text))
        for module in ROUTER_RE.findall(text):
            found.update({table: module for _, table, _ in ENTRY_RE.findall(text)})
    return found


@lru_cache(maxsize=None)
def device_types():
    """{NAME_TYPE: ID} of every driver."""
    return {f"{name}_TYPE": int(value, 0) for path in sources(".c") for name, value in TYPE_RE.findall(code(path))}


def op_code(symbol, modules):
    """The full code, (module << 8) | number, of an op outside the tables (a device's CREATE), or None. `modules` gives
    the MODULE_ID_* their numbers."""
    define = re.compile(rf"^[ \t]*#define[ \t]+{symbol}[ \t]+(.+)$|\b{symbol}\s*=\s*(\w+\([^()\n]*\))", re.MULTILINE)
    for path in sources(".h", ".c"):
        m = define.search(code(path))
        if m:
            return evaluate((m.group(1) or m.group(2)).strip(), modules, f"{rel(path)}: {symbol}")
    return None
