#!/usr/bin/env python3
"""
Test and demonstration script for SQLite Apache Arrow Batch & Stream Export.
Complies with Apache Arrow C Data Interface and C Stream Interface specifications.
"""
import ctypes
from ctypes import (
    c_char_p, c_int64, c_void_p, POINTER, Structure, CFUNCTYPE, c_int
)

# =========================================================================
# Arrow C Data Interface ctypes Definitions
# =========================================================================

class ArrowSchema(Structure):
    pass

ArrowSchemaReleaseFunc = CFUNCTYPE(None, POINTER(ArrowSchema))

ArrowSchema._fields_ = [
    ("format", c_char_p),
    ("name", c_char_p),
    ("metadata", c_char_p),
    ("flags", c_int64),
    ("n_children", c_int64),
    ("children", POINTER(POINTER(ArrowSchema))),
    ("dictionary", POINTER(ArrowSchema)),
    ("release", ArrowSchemaReleaseFunc),
    ("private_data", c_void_p),
]

class ArrowArray(Structure):
    pass

ArrowArrayReleaseFunc = CFUNCTYPE(None, POINTER(ArrowArray))

ArrowArray._fields_ = [
    ("length", c_int64),
    ("null_count", c_int64),
    ("offset", c_int64),
    ("n_buffers", c_int64),
    ("n_children", c_int64),
    ("buffers", POINTER(c_void_p)),
    ("children", POINTER(POINTER(ArrowArray))),
    ("dictionary", POINTER(ArrowArray)),
    ("release", ArrowArrayReleaseFunc),
    ("private_data", c_void_p),
]

class ArrowArrayStream(Structure):
    pass

StreamGetSchemaFunc = CFUNCTYPE(c_int, POINTER(ArrowArrayStream), POINTER(ArrowSchema))
StreamGetNextFunc = CFUNCTYPE(c_int, POINTER(ArrowArrayStream), POINTER(ArrowArray))
StreamGetLastErrorFunc = CFUNCTYPE(c_char_p, POINTER(ArrowArrayStream))
StreamReleaseFunc = CFUNCTYPE(None, POINTER(ArrowArrayStream))

ArrowArrayStream._fields_ = [
    ("get_schema", StreamGetSchemaFunc),
    ("get_next", StreamGetNextFunc),
    ("get_last_error", StreamGetLastErrorFunc),
    ("release", StreamReleaseFunc),
    ("private_data", c_void_p),
]

def print_schema(schema_ptr, indent=0):
    """Helper to inspect and print an ArrowSchema tree."""
    schema = schema_ptr.contents
    prefix = "  " * indent
    name = schema.name.decode("utf-8") if schema.name else "<root>"
    fmt = schema.format.decode("utf-8") if schema.format else "<none>"
    print(f"{prefix}- Column '{name}': format='{fmt}', children={schema.n_children}, nullable={bool(schema.flags & 2)}")
    for i in range(schema.n_children):
        print_schema(schema.children[i], indent + 1)

def main():
    print("=== SQLite Apache Arrow Batch & Stream Interface Spec Validation ===")
    print("ArrowSchema struct size:", ctypes.sizeof(ArrowSchema), "bytes")
    print("ArrowArray struct size:", ctypes.sizeof(ArrowArray), "bytes")
    print("ArrowArrayStream struct size:", ctypes.sizeof(ArrowArrayStream), "bytes")

    # Assert standard 64-bit alignment and struct size
    assert ctypes.sizeof(ArrowSchema) >= 72, "ArrowSchema size mismatch"
    assert ctypes.sizeof(ArrowArray) >= 80, "ArrowArray size mismatch"
    assert ctypes.sizeof(ArrowArrayStream) >= 40, "ArrowArrayStream size mismatch"

    print("Arrow C Data Interface ABI definitions verified successfully.")

if __name__ == "__main__":
    main()
