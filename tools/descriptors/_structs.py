"""The layout of the C structs under components/, as the 32-bit target has it: what goes on the wire, field by field."""
import re
from functools import lru_cache
from typing import List, NamedTuple, Optional

from _common import fail, read, rel, sources
from generate_enums import DEFINE_RE, evaluate

# C scalar type -> (wire type name, byte width, natural alignment on the 32-bit target).
C_SCALARS = {
    "uint8_t": ("u8", 1, 1),
    "int8_t": ("i8", 1, 1),
    "uint16_t": ("u16", 2, 2),
    "int16_t": ("i16", 2, 2),
    "uint32_t": ("u32", 4, 4),
    "int32_t": ("i32", 4, 4),
    "uint64_t": ("u64", 8, 8),
    "int64_t": ("i64", 8, 8),
    "float": ("f32", 4, 4),
    "char": ("string", 1, 1),
    "bool": ("u8", 1, 1),
}

COMMENT_RE = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)
TYPEDEF_RE = re.compile(r"typedef\s+struct(?P<head>[^{;]*)\{(?P<body>[^{}]*)\}(?P<tail>[^;{}]*?)\b(?P<name>\w+)\s*;")
ENUM_BODY_RE = re.compile(r"\benum\b[^{;]*\{([^{}]*)\}")
ALIAS_RE = re.compile(r"typedef\s+(\w+)\s+(\w+)\s*;")
SIZED_ENUM_RE = re.compile(r"typedef\s+enum(?:\s+\w+)?\s*:\s*(\w+)\s*\{[^{}]*\}\s*(\w+)\s*;")
FIELD_RE = re.compile(r"(?P<ctype>[A-Za-z_]\w*)\s+(?P<name>[A-Za-z_]\w*)(?:\[(?P<count>[^\]]*)\])?")
ASSERT_RE = re.compile(r"_Static_assert\s*\((.*?),\s*\"", re.DOTALL)
SIZEOF_RE = re.compile(r"sizeof\s*\(\s*(\w+)\s*\)\s*==\s*(\d+)u?\s*(?=&&|\|\||\)|$)")  # a plain number, no `2 + HEAD`


class Member(NamedTuple):
    """A field of a struct. `count` is None for a field that is no array, `struct` for one that is a scalar."""
    name: str
    ctype: str
    offset: int
    width: int  # of one element
    count: Optional[int]
    struct: Optional["Struct"]

    @property
    def size(self):
        return self.width * (1 if self.count is None else self.count)


class Struct(NamedTuple):
    path: str
    packed: bool
    size: int
    align: int
    members: List[Member]


def strip_comments(text):
    return COMMENT_RE.sub("", text)


@lru_cache(maxsize=None)
def code(path):
    """The text of a source without its comments."""
    return strip_comments(read(path))


@lru_cache(maxsize=None)
def struct_sizes():
    """{type name: bytes} of every `sizeof(T) == N` a _Static_assert under components/ pins down."""
    sizes = {}
    for path in sources(".c", ".h"):
        for condition in ASSERT_RE.findall(read(path)):
            sizes.update({name: int(size) for name, size in SIZEOF_RE.findall(condition)})
    return sizes


@lru_cache(maxsize=None)
def typedefs():
    """{name: [(path, packed, body)]} of every `typedef struct { ... } name;` under components/."""
    found = {}
    for path in sources(".h", ".c"):
        for m in TYPEDEF_RE.finditer(code(path)):
            packed = "packed" in m.group("head") or "packed" in m.group("tail")
            found.setdefault(m.group("name"), []).append((path, packed, m.group("body")))
    return found


@lru_cache(maxsize=None)
def aliases():
    """{name: type} of every `typedef type name;` and `typedef enum tag : type { ... } name;` under components/."""
    return {name: ctype for path in sources(".h", ".c") for regex in (ALIAS_RE, SIZED_ENUM_RE)
            for ctype, name in regex.findall(code(path))}


@lru_cache(maxsize=None)
def enum_member(name):
    """The value of a member of an enum under components/, or None. A member with no value is the one before it plus 1."""
    member = re.compile(rf"(?:^|,)\s*{name}\s*(?:=|,|$)")
    for path in sources(".h", ".c"):
        for body in ENUM_BODY_RE.findall(code(path)):
            if not member.search(body):
                continue
            names, value = {}, -1
            for item in filter(None, (x.strip() for x in body.split(","))):
                word, _, expr = (x.strip() for x in item.partition("="))
                value = evaluate(expr, names, f"{rel(path)}: {word}") if expr else value + 1
                names[word] = value
                if word == name:
                    return value
    return None


def array_count(path, expr, context):
    """An array's length: an integer expression over #defines, those of the source itself too, and enum members."""
    own = {name: value for name, params, value in DEFINE_RE.findall(read(path)) if not params}
    names = {}
    for word in re.findall(r"[A-Za-z_]\w*", expr):
        value = evaluate(own[word], {}, context) if word in own else enum_member(word)
        if value is not None:
            names[word] = value
    return evaluate(expr, names, context)


@lru_cache(maxsize=None)
def struct(name):
    """The Struct `name`, or None when no source has it. A field it cannot read (a pointer) fails: it is no wire struct."""
    name = aliases().get(name, name)
    found = typedefs().get(name)
    if not found:
        return None
    if len(found) > 1:
        fail(f"struct {name} is defined twice: {', '.join(rel(path) for path, _, _ in found)}")
    path, packed, body = found[0]
    members, offset, max_align = [], 0, 1
    for statement in filter(None, (s.strip() for s in body.split(";"))):
        m = FIELD_RE.fullmatch(statement)
        if not m:
            fail(f"{rel(path)}: {name}: cannot read field `{statement}`")
        ctype, field, count = m.group("ctype"), m.group("name"), m.group("count")
        ctype = aliases().get(ctype, ctype)
        if count is not None and not count.strip():
            continue  # a flexible array member (`uint8_t data[]`): no part of sizeof()
        inner = None if ctype in C_SCALARS else struct(ctype)
        if ctype not in C_SCALARS and inner is None:
            fail(f"{rel(path)}: {name}.{field}: unsupported field type `{ctype}`")
        width, align = C_SCALARS[ctype][1:] if inner is None else (inner.size, inner.align)
        if not packed:
            max_align = max(max_align, align)
            offset += -offset % align
        if count is not None:
            count = array_count(path, count.strip(), f"{rel(path)}: {name}.{field}")
        members.append(Member(field, ctype, offset, width, count, inner))
        offset += members[-1].size
    size = offset + -offset % max_align
    if struct_sizes().get(name, size) != size:
        fail(f"{rel(path)}: {name} reads as {size} bytes, its _Static_assert says {struct_sizes()[name]}")
    return Struct(rel(path), packed, size, max_align, members)
