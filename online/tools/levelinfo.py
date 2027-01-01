# The levels the game really has: NewerRes/LevelInfo.bin -> {(world file, level file): (shown world, shown level, name)}
import struct
def levels(path):
    d = open(path, 'rb').read(); L = {}
    for i in range(struct.unpack_from('>I', d, 4)[0]):
        o = struct.unpack_from('>I', d, 8 + 4 * i)[0]
        for j in range(struct.unpack_from('>I', d, o)[0]):
            e = o + 4 + 12 * j; w, l, dw, dl, n = d[e:e + 5]; no = struct.unpack_from('>I', d, e + 8)[0]
            L[(w + 1, l + 1)] = (dw, dl, bytes((x - 0x30) & 0xFF for x in d[no:no + n]).decode('latin1'))
    return L
