import sys
src, dst = sys.argv[1], sys.argv[2]
data = bytearray(open(src, 'rb').read())
assert len(data) == 218 and data[:4] == b'FBVP'
# hardware row index -> CC (LoopMind profile)
cc = {11: 20, 12: 21, 1: 22, 0: 23, 10: 24, 7: 25, 8: 26, 6: 27,
      2: 28, 3: 29, 4: 30, 5: 31, 9: 32, 16: 33, 13: 34, 14: 35, 15: 36}
PEDALS = {13, 14, 15}
for i in range(17):
    o = 48 + i * 10
    c = cc[i]
    if i in PEDALS:
        row = [i, 1, 0, 4, 1, 0, c, 127, 0, 0]
    else:
        row = [i, 1, 0, 3, 1, 0, c, 127, c, 0]   # mode 03 = momentary (verify in GUI)
    data[o:o + 10] = bytes(row)
open(dst, 'wb').write(data)
