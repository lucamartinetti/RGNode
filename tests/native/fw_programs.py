"""Images that tests/native/fw_vectors.py and tests/update_checks.py both make: bytes from the generator the
C++ tests have too, and small programs shaped as ESP32-S3 app images for the address-aware difference.
Needs nothing but Python."""

import struct


def generate(seed, length):
    """Bytes from xorshift32, the same as generate() in the tests."""
    out = bytearray()
    state = seed
    while len(out) < length:
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        out += struct.pack("<I", state)
    return bytes(out[:length])


# ─── A program for the address-aware difference ─────────────────────────────
# An image shaped as an ESP32-S3 app image, with what makes a real difference
# large: functions that call each other and load addresses from literals in
# front of them, a table of function addresses and text in the constants,
# stored addresses in the data, variables behind the data. program() lays it
# out as a linker would, so a function or a text put in moves everything
# behind it and every reference to it.
CODE_AT, CONSTANTS_AT, DATA_AT = 0x42000020, 0x3C000020, 0x3FC90000


def _filler(seed, count):
    """`count` instructions that are neither calls nor constant loads: two bytes when the first byte's
    low four bits are 8 or more, three otherwise, as the Xtensa instruction set has it."""
    out = bytearray()
    source = generate(seed, 4 * count)
    for i in range(count):
        first, second, third, kind = source[4 * i:4 * i + 4]
        if kind & 1:
            out += bytes([(first & 0xF0) | (8 + (first & 7)), second])
        else:
            out += bytes([(first & 0xF0) | (0, 2, 3, 4, 6, 7)[first % 6], second, third])
    return bytes(out)


def program(functions, texts, variables, cut=0):
    """functions: (name, filler seed, filler instructions, names of the functions called,
    names of the texts, variables and functions whose address is loaded). With `cut`, the data is in two
    segments, cut there, and the segments are in another order."""
    def padded(data):
        return data + bytes(-len(data) % 4)
    # The constants: the texts, then the address of every function.
    text_at, constants = {}, bytearray()
    for name in texts:
        text_at[name] = CONSTANTS_AT + len(constants)
        constants += padded(name.encode() + b"\x00")
    table_at = CONSTANTS_AT + len(constants)
    # The data: the address of every text; the variables follow it, with no bytes in the image.
    data_size = 4 * len(texts)
    variable_at = {name: DATA_AT + data_size + 4 * i for i, name in enumerate(variables)}
    # The code: for each function its literals, then its instructions.
    function_at, sizes, at = {}, {}, CODE_AT
    for name, seed, count, calls, loads in functions:
        body = 3 + 3 * len(loads) + 3 * len(calls) + len(_filler(seed, count)) + 2
        function_at[name] = at + 4 * len(loads)
        sizes[name] = 4 * len(loads) + body + (-body % 4)
        at += sizes[name]
    address_of = {**text_at, **variable_at, **function_at}
    code = bytearray()
    for name, seed, count, calls, loads in functions:
        start = CODE_AT + len(code)
        for loaded in loads:
            code += struct.pack("<I", address_of[loaded])
        code += b"\x36\x41\x00"                                    # entry a1, 32
        for i, loaded in enumerate(loads):
            pc = CODE_AT + len(code)
            offset = ((start + 4 * i) - ((pc + 3) & ~3)) >> 2
            code += bytes([0x81]) + struct.pack("<H", offset & 0xFFFF)   # l32r a8, the literal
        for called in calls:
            pc = CODE_AT + len(code)
            offset = (function_at[called] - ((pc & ~3) + 4)) >> 2
            code += struct.pack("<I", 0x25 | ((offset & 0x3FFFF) << 6))[:3]   # call8
        code += _filler(seed, count) + b"\x1d\xf0"                   # retw.n
        code += bytes(-len(code) % 4)
        assert len(code) == start - CODE_AT + sizes[name]
    constants += b"".join(struct.pack("<I", function_at[f[0]]) for f in functions)
    data = b"".join(struct.pack("<I", text_at[name]) for name in texts)
    segments = [(CONSTANTS_AT, bytes(constants)), (DATA_AT, data), (CODE_AT, bytes(code))]
    if cut:
        # As the build tool does with what goes to RAM: in two pieces, around what is read from flash in place.
        segments = [(DATA_AT, data[:cut]), (CODE_AT, bytes(code)), (CONSTANTS_AT, bytes(constants)), (DATA_AT + cut, data[cut:])]
    header = bytearray(24)
    header[0], header[1] = 0xE9, len(segments)
    struct.pack_into("<I", header, 4, function_at[functions[0][0]])
    struct.pack_into("<H", header, 12, 9)                           # the chip: an ESP32-S3
    image = bytes(header)
    for address, contents in segments:
        image += struct.pack("<II", address, len(contents)) + contents
    return image + bytes(15) + bytes([0xEF])                        # what follows the segments in a real image


def program_parts(functions_count, seed):
    names = ["f%d" % i for i in range(functions_count)]
    texts = ["text number %d of the program" % i for i in range(functions_count // 2)]
    variables = ["v%d" % i for i in range(functions_count // 2)]
    picks = generate(seed, 16 * functions_count)
    functions = []
    for i, name in enumerate(names):
        row = picks[16 * i:16 * i + 16]
        calls = [names[row[j] % functions_count] for j in range(1 + row[0] % 3)]
        loads = [(texts, variables, names)[row[4 + j] % 3][row[8 + j] % (functions_count // 2)] for j in range(1 + row[1] % 3)]
        functions.append((name, seed * 1000 + i, 4 + row[2] % 24, calls, loads))
    return functions, texts, variables


def aware_images(functions_count=40, seed=21, cut=0):
    """A program, and the same program with a function, a text and a variable more, each near the front.
    With `cut`, the new image's segments are cut and ordered in another way than the base's."""
    functions, texts, variables = program_parts(functions_count, seed)
    base = program(functions, texts, variables)
    more = list(functions)
    more.insert(3, ("added", seed * 1000 + 999, 9, [functions[5][0], functions[40 % functions_count][0]], [texts[0], variables[1]]))
    more[10] = (more[10][0], more[10][1], more[10][2], more[10][3] + ["added"], more[10][4])
    new = program(more, ["a text put in front"] + texts, ["counter"] + variables, cut=cut)
    return base, new
