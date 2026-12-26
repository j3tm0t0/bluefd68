#!/usr/bin/env python3
"""メニューの本体を圧縮する (展開は src/bluefd68_sram.S)。

形式: 先頭に展開後の長さ.w。以下、ビット列とバイトが混ざる (ビットは上位から、足りなくなったら次の 1 バイトを読む)
  0            1 バイトをそのまま写す
  1 g [b] n    前に出たものを n+1 バイト写す。g=1 なら前回と同じ距離、それ以外は距離-1 = (g-2)*256+b
g と n は 1 以上の数で、1 から始めて「1, 次の桁」を繰り返し、0 で終わる。
"""
import struct, sys

def gamma(n): return 2 * n.bit_length() - 1

def parse(d):
    INF = 1 << 60
    cost, frm, rep = [INF] * (len(d) + 1), [None] * (len(d) + 1), [0] * (len(d) + 1)
    cost[0] = 0
    seen = {}
    for i in range(len(d)):
        def relax(j, c, how, off):
            if c < cost[j]:
                cost[j], frm[j], rep[j] = c, how, off
        relax(i + 1, cost[i] + 9, (i, 0), rep[i])
        def match(off, start, base):
            n = 0
            while i + n < len(d) and d[i + n] == d[i + n - off]:
                n += 1
            for k in range(start, n + 1):
                relax(i + k, base + gamma(k - 1), (i, off), off)
            return max(start, n + 1)
        if rep[i]:
            match(rep[i], 2, cost[i] + 1 + gamma(1))
        key, k = d[i:i + 2], 2
        for p in reversed(seen.get(key, ())):       # 近いほうから。長くなるときだけ調べる
            off = i - p
            if i + k <= len(d) and d[p:p + k] == d[i:i + k]:
                k = match(off, k, cost[i] + 1 + gamma(((off - 1) >> 8) + 2) + 8)
        seen.setdefault(key, []).append(i)
    ops, i = [], len(d)
    while i:
        j, off = frm[i]
        ops.append((j, off, i - j))
        i = j
    return ops[::-1]

def pack(d):
    out, bit, n = bytearray(struct.pack(">H", len(d))), None, 0
    def put(b):
        nonlocal bit, n
        if n == 0:
            bit, n = len(out), 8
            out.append(0)
        n -= 1
        out[bit] |= b << n
    def num(v):
        for c in bin(v)[3:]:
            put(1); put(int(c))
        put(0)
    last = 0
    for i, off, k in parse(d):
        if off == 0:
            put(0); out.append(d[i])
            continue
        put(1)
        if off == last:
            num(1)
        else:
            num(((off - 1) >> 8) + 2); out.append((off - 1) & 0xff)
        num(k - 1)
        last = off
    return bytes(out)

def unpack(s):
    size, pos, out, n, cur, last = struct.unpack(">H", s[:2])[0], 2, bytearray(), 0, 0, 0
    def get():
        nonlocal pos, n, cur
        if n == 0:
            cur, n, pos = s[pos], 8, pos + 1
        n -= 1
        return cur >> n & 1
    def num():
        v = 1
        while get(): v = v * 2 + get()
        return v
    while len(out) < size:
        if not get():
            out.append(s[pos]); pos += 1
            continue
        g = num()
        if g > 1:
            last = (g - 2) * 256 + s[pos] + 1; pos += 1
        for _ in range(num() + 1):
            out.append(out[-last])
    return bytes(out)

if __name__ == "__main__":
    data = open(sys.argv[1], "rb").read()
    packed = pack(data)
    assert unpack(packed) == data
    open(sys.argv[2], "wb").write(packed)
    print(f"{sys.argv[1]}: {len(data)} -> {len(packed)} bytes")
