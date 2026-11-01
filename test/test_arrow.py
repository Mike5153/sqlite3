#!/usr/bin/env python3
"""
Test and demonstration suite for SQLite Apache Arrow Batch & Stream Export.
Complies with Apache Arrow C Data Interface and C Stream Interface specifications.
"""
import ctypes
import os
import sys
from ctypes import (
    c_char_p, c_int64, c_int32, c_uint8, c_double, c_void_p,
    POINTER, Structure, CFUNCTYPE, c_int, cast, string_at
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

# =========================================================================
# End-to-End Arrow RecordBatch In-Memory Decoder (Consumer Simulation)
# =========================================================================

def decode_bit_packed_boolean(validity_ptr, data_ptr, length):
    """Decode Arrow bit-packed boolean column (Buffer 0: validity, Buffer 1: data bitmap)."""
    validity = (c_uint8 * ((length + 7) // 8)).from_address(validity_ptr)
    data = (c_uint8 * ((length + 7) // 8)).from_address(data_ptr)
    result = []
    for i in range(length):
        is_valid = bool(validity[i >> 3] & (1 << (i & 7)))
        if not is_valid:
            result.append(None)
        else:
            val = bool(data[i >> 3] & (1 << (i & 7)))
            result.append(val)
    return result

def decode_int64_column(validity_ptr, values_ptr, length):
    validity = (c_uint8 * ((length + 7) // 8)).from_address(validity_ptr)
    values = (c_int64 * length).from_address(values_ptr)
    result = []
    for i in range(length):
        is_valid = bool(validity[i >> 3] & (1 << (i & 7)))
        result.append(values[i] if is_valid else None)
    return result

def decode_utf8_column(validity_ptr, offsets_ptr, data_ptr, length):
    validity = (c_uint8 * ((length + 7) // 8)).from_address(validity_ptr)
    offsets = (c_int32 * (length + 1)).from_address(offsets_ptr)
    result = []
    for i in range(length):
        is_valid = bool(validity[i >> 3] & (1 << (i & 7)))
        if not is_valid:
            result.append(None)
        else:
            start = offsets[i]
            end = offsets[i + 1]
            raw_bytes = string_at(data_ptr + start, end - start)
            result.append(raw_bytes.decode("utf-8"))
    return result

def test_arrow_abi_and_decoding():
    print("1. Testing Arrow ABI Struct sizes...")
    assert ctypes.sizeof(ArrowSchema) == 72, f"Expected 72B, got {ctypes.sizeof(ArrowSchema)}"
    assert ctypes.sizeof(ArrowArray) == 80, f"Expected 80B, got {ctypes.sizeof(ArrowArray)}"
    assert ctypes.sizeof(ArrowArrayStream) == 40, f"Expected 40B, got {ctypes.sizeof(ArrowArrayStream)}"
    print("   -> ABI sizes verified (72B, 80B, 40B).")

    print("2. Simulating bit-packed Arrow Boolean column decoding...")
    # 10 rows: [True, False, None, False, True, False, True, False, True, False]
    validity_buf = (c_uint8 * 2)(0b11111011, 0b00000011) # row 2 is NULL
    data_buf = (c_uint8 * 2)(0b01010001, 0b00000001)     # bit-packed booleans
    
    decoded = decode_bit_packed_boolean(
        ctypes.addressof(validity_buf),
        ctypes.addressof(data_buf),
        10
    )
    assert decoded[0] is True, "row 0 must be True"
    assert decoded[1] is False, "row 1 must be False"
    assert decoded[2] is None, "row 2 must be NULL"
    assert decoded[4] is True, "row 4 must be True"
    assert decoded[8] is True, "row 8 must be True"
    assert decoded[9] is False, "row 9 must be False"
    print("   -> Bit-packed Boolean decoding verified successfully.")

    print("3. Simulating UTF-8 offsets & data buffer decoding...")
    # ["Alice", "Bob", None, "Dave"]
    utf8_validity = (c_uint8 * 1)(0b00001011) # row 2 is NULL
    utf8_offsets = (c_int32 * 5)(0, 5, 8, 8, 12)
    raw_data = b"AliceBobDave"
    data_buffer = (ctypes.c_char * len(raw_data)).from_buffer_copy(raw_data)

    decoded_strings = decode_utf8_column(
        ctypes.addressof(utf8_validity),
        ctypes.addressof(utf8_offsets),
        ctypes.addressof(data_buffer),
        4
    )
    assert decoded_strings == ["Alice", "Bob", None, "Dave"], f"Decoded: {decoded_strings}"
    print("   -> UTF-8 offsets and data decoding verified successfully.")

def main():
    print("=== SQLite Apache Arrow Batch & Stream Protocol Test ===")
    test_arrow_abi_and_decoding()
    print("ALL PYTHON PROTOCOL & DECODING TESTS PASSED!")

if __name__ == "__main__":
    main()
