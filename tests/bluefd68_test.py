#!/usr/bin/env python3
"""bluefd68 の自動試験。Toolbox のまねができる pix68k の上で、組み込みから起動までを確かめる。

ROM、Human68k、XDF はこの repo に入れない。環境変数で場所を指定する:
  PIX68K  Toolbox のまねを足した pix68k
  KIT     test.hds (Human68k 入り)、SCSIEXROM.dat、s0.dat (SRAM)、hdsadd.py、setauto.py のあるディレクトリ
  ROMS    IPLROMXV.DAT、IPLROMCO.DAT、IPLROM30.DAT のあるディレクトリ (無ければ版違いの試験を省く)
  SHARED  HALFLING.XDF と、任意で GAME1.XDF / GAME2.XDF / HUMAN302.XDF のあるディレクトリ
先に make all testdisks HALFLING=<dir> を実行しておく。
usage: tests/bluefd68_test.py [-o 出力先] [試験名...]
"""
import argparse, os, re, shutil, socket, struct, subprocess, sys, threading, time, zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BUILD = Path(__file__).resolve().parent.parent/"build"
env = lambda n: Path(os.environ[n]).expanduser() if n in os.environ else None
PIX68K, KIT, ROMS, SHARED = (env(n) for n in ("PIX68K", "KIT", "ROMS", "SHARED"))
MB = 1 << 20

def u16(d, o): return struct.unpack(">H", d[o:o+2])[0]
def u32(d, o): return struct.unpack(">I", d[o:o+4])[0]

class Run:
    """1 回分の実行。sram は入力の SRAM (bytes)、text は最後の画面、after は終わったあとの SRAM"""
    def __init__(self, dir, hds, sram, files=(), press="", frames=1500, ram=12, toolbox=True, args=(), press_after=420, internal=False, readonly=(), **extra):
        dir.mkdir(parents=True)
        shutil.copy(hds, dir/"d.hds")
        (dir/"s.dat").write_bytes(sram)
        (dir/"t.cfg").write_text(f"cpu = 68000\nclock = 16\nram = {ram}\n")
        (dir/"shared").mkdir()
        for f in files:
            shutil.copy(SHARED/f, dir/"shared"/f)
        for name, data in extra.pop("make", {}).items():
            (dir/"shared"/name).parent.mkdir(parents=True, exist_ok=True)
            (dir/"shared"/name).write_bytes(data)
        for name in readonly:
            (dir/"shared"/name).chmod(0o444)
        e = dict(os.environ, SDL_VIDEODRIVER="dummy", **extra)
        if toolbox:
            e["PIX68K_TOOLBOX_DIR"] = str(dir/"shared")
        ex = [] if internal else ["--scsi-ex", "--scsi-ex-rom", KIT/"SCSIEXROM.dat"]
        cmd = [PIX68K, "--config", "t.cfg", *ex, "--sc", "0", "d.hds",
               "--sram", "s.dat", "--sram-memsize", "keep", "--no-wait", "--no-audio", "--frames", str(frames),
               "--dump-text", "--screenshot", "o.ppm", *args]
        if press:
            cmd += ["--press", press, "--press-after", str(press_after)]
        p = subprocess.run([str(c) for c in cmd], cwd=dir, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=170)
        self.log = p.stdout.decode("utf-8", "replace")
        (dir/"log").write_text(self.log)
        self.text = "\n".join(l[1:].rstrip() for l in self.log.splitlines() if l.startswith("|"))
        self.after = (dir/"s.dat").read_bytes()
        self.dir = dir

def need(cond, msg):
    if not cond:
        raise AssertionError(msg)

def has(r, *pats):
    for p in pats:
        need(re.search(p, r.text), f"画面に {p!r} がない")

HUMAN = r"Command version"           # test.hds の Human68k が起動した
SPACE = "2c"

class Tests:
    def __init__(self, out, base, installed, uninst_hds, restore_hds, once_hds, status_hds):
        self.out, self.hds, self.sram, self.uninst_hds = out, base, installed, uninst_hds
        self.restore_hds, self.once_hds, self.status_hds = restore_hds, once_hds, status_hds
        self.orig = (KIT/"s0.dat").read_bytes()
        self.mem = u32(installed, 8)
    def run(self, name, **kw):
        s = bytearray(kw.pop("sram", self.sram))
        keep = kw.pop("keep_timeout", False) or kw.get("press")
        if not keep and s[0x111] == 10:
            s[0x111] = 2                    # 秒読みを短くして、試験の時間を減らす
        return Run(self.out/name, kw.pop("hds", self.hds), bytes(s), **kw)

    def t_boot(self):
        "XDF を選んで起動すると、メモリ容量が減る。次の起動で元に戻る"
        r = self.run("boot", files=["HALFLING.XDF"], press="enter", make={"HELLO.TXT": b"hello"})
        has(r, r"yunkya2", r"A:\\>")
        need(u32(r.after, 8) == self.mem - 2*MB, f"メモリ容量 {u32(r.after, 8):#x}")
        need(u32(r.after, 0x112) == self.mem, "元の容量が残っていない")
        r = self.run("boot2", sram=r.after, frames=1700)
        has(r, HUMAN)
        need(u32(r.after, 8) == self.mem and u32(r.after, 0x112) == 0, "メモリ容量が戻っていない")
    def t_timeout(self):
        "何も押さなければ通常の起動に進む"
        r = self.run("timeout", files=["HALFLING.XDF"], frames=1700)
        has(r, HUMAN)
        need(r.after[0x123] == 2, f"結果 {r.after[0x123]}")
        a, b = bytearray(r.after[:0x4000]), bytearray(self.sram[:0x4000])
        a[0x123] = b[0x123] = 0; b[0x111] = 2             # 結果の記録だけは変わる
        need(a == b, "SRAM が変わった")
    def t_esc(self):
        "ESC で通常の起動に進む"
        has(self.run("esc", files=["HALFLING.XDF"], press="esc", frames=1600), HUMAN)
    def t_no_toolbox(self):
        "Toolbox が無ければ通常の起動に進む"
        has(self.run("no_toolbox", toolbox=False, frames=3000), HUMAN)
    def t_empty(self):
        "XDF が 1 つも無ければ通常の起動に進む"
        has(self.run("empty", make={"HELLO.TXT": b"hello"}, frames=1600), HUMAN)
    def t_old_firmware(self):
        "1 回に 4KB しか返さない古いファームでも起動する"
        has(self.run("old", files=["HALFLING.XDF"], press="enter", PIX68K_TOOLBOX_OLD="1"), r"yunkya2", r"A:\\>")
    def t_read_error(self):
        "読み込みに失敗したらメッセージを出し、メモリ容量は変えない"
        r = self.run("read_error", files=["HALFLING.XDF"], press="enter", PIX68K_TOOLBOX_FAIL="100")
        has(r, "read error", "press any key")
        need(u32(r.after, 8) == self.mem, "メモリ容量が変わった")
    def t_no_memory(self):
        "メモリが足りなければメッセージを出す (2MB)"
        s = bytearray(self.sram); s[8:12] = struct.pack(">I", 2*MB)
        r = self.run("no_memory", files=["HALFLING.XDF"], press="enter", ram=2, sram=bytes(s))
        has(r, "not enough memory")
        need(u32(r.after, 8) == 2*MB, "メモリ容量が変わった")
    def t_memory_4mb(self):
        "4MB の機種で 2 枚 (残り 1MB)"
        s = bytearray(self.sram); s[8:12] = struct.pack(">I", 4*MB)
        data = (SHARED/"HALFLING.XDF").read_bytes()
        r = self.run("memory_4mb", press=f"{SPACE},down,{SPACE},enter", ram=4, sram=bytes(s), make={"A.XDF": data, "B.XDF": data})
        has(r, r"yunkya2", r"A:\\>")
        need(u32(r.after, 8) == 1*MB, f"メモリ容量 {u32(r.after, 8):#x}")
    def t_reserved(self):
        "xdfboot -s で容量を減らしてあるとき (9MB) は、そのまま使って容量を変えない"
        s = bytearray(self.sram); s[8:12] = struct.pack(">I", 9*MB)
        r = self.run("reserved", files=["HALFLING.XDF"], press="enter", sram=bytes(s))
        has(r, r"yunkya2")
        need(u32(r.after, 8) == 9*MB and u32(r.after, 0x112) == 0, "メモリ容量が変わった")
    def t_list(self):
        "一覧は名前の順。XDF の大きさでないファイルは出ない。多いときは送る"
        data = (SHARED/"HALFLING.XDF").read_bytes()
        make = {f"g{i:02}.xdf": data for i in range(25)}
        make["a.txt"] = b"x"; make["Small.xdf"] = b"x"
        r = self.run("list", make=make, press="up," + SPACE, frames=500, PIX68K_TOOLBOX_WRITE="1")
        has(r, "writes go to the SD card")
        has(r, r"25 disks", r"> \[0\] g24\.xdf", r"  \[ \] g05\.xdf")
        need("mall" not in r.text and "a.txt" not in r.text and "g04" not in r.text, "余計な行がある")
    def t_select(self):
        "選んだ順がドライブの順になり、取り消すと詰まる"
        data = (SHARED/"HALFLING.XDF").read_bytes()
        r = self.run("select", make={f"{c}.xdf": data for c in "abc"},
                     press=f"{SPACE},down,{SPACE},down,{SPACE},up,up,{SPACE}", frames=520)
        has(r, r"> \[ \] a\.xdf", r"\[0\] b\.xdf", r"\[1\] c\.xdf")
    def t_set_select(self):
        "組の 1 枚目を選ぶと、2 枚目以降も入る。区切りのない番号は組にしない"
        data = (SHARED/"HALFLING.XDF").read_bytes()
        names = ["a_1.xdf", "A_2.XDF", "a_3.xdf", "a_5.xdf", "xy1.xdf", "xy2.xdf"]
        r = self.run("set_select", make={n: data for n in names}, press=SPACE, frames=500)
        has(r, r"> \[0\] a_1\.xdf", r"\[1\] A_2\.XDF", r"\[2\] a_3\.xdf", r"\[ \] a_5\.xdf", r"\[ \] xy1\.xdf")
        r = self.run("set_none", make={n: data for n in names}, press=f"up,up,{SPACE}", frames=500)
        has(r, r"> \[0\] xy1\.xdf", r"\[ \] xy2\.xdf", r"\[ \] a_1\.xdf")
    def t_set_cancel(self):
        "1 枚目を取り消すと組ごと消え、2 枚目を取り消すと 1 枚目だけ残る"
        data = (SHARED/"HALFLING.XDF").read_bytes()
        names = ["g (Disk A).xdf", "g (Disk B).xdf"]
        r = self.run("set_cancel", make={n: data for n in names}, press=f"{SPACE},{SPACE}", frames=500)
        has(r, r"> \[ \] g \(Disk A\)", r"\[ \] g \(Disk B\)")
        r = self.run("set_single", make={n: data for n in names}, press=f"{SPACE},down,{SPACE}", frames=500)
        has(r, r"\[0\] g \(Disk A\)", r"> \[ \] g \(Disk B\)")
    def t_set_boot(self):
        "1 枚目でリターンを押すだけで 2 枚とも読める"
        d = [(BUILD/"sdcheck0.xdf").read_bytes(), (SHARED/"HALFLING.XDF").read_bytes()]
        r = self.run("set_boot", make={"CHECK-1.XDF": d[0], "CHECK-2.XDF": d[1]}, press="enter", frames=2500)
        has(r, "sdcheck: done", "range: REEEEE", *(rf"drive {i}: crc32 {zlib.crc32(x):08X}" for i, x in enumerate(d)))
    def t_set_memory(self):
        "4MB の機種では、3 枚組でも入る 2 枚までにする"
        s = bytearray(self.sram); s[8:12] = struct.pack(">I", 4*MB)
        data = (SHARED/"HALFLING.XDF").read_bytes()
        r = self.run("set_memory", make={f"G_{i}.XDF": data for i in "123"}, press=SPACE, ram=4, sram=bytes(s), frames=500)
        has(r, r"\[0\] G_1", r"\[1\] G_2", r"\[ \] G_3")
    def t_set_auto(self):
        "自動起動に 1 枚目だけを書いても、2 枚目が入る"
        d = [(BUILD/"sdcheck0.xdf").read_bytes(), (SHARED/"HALFLING.XDF").read_bytes()]
        r = self.run("set_auto", sram=self.auto("CHECK_1.XDF"), make={"CHECK_1.XDF": d[0], "CHECK_2.XDF": d[1]}, frames=2500)
        has(r, "sdcheck: done", "range: REEEEE", *(rf"drive {i}: crc32 {zlib.crc32(x):08X}" for i, x in enumerate(d)))
    def swap(self, name, **kw):
        base = bytearray((BUILD/"sdswap.xdf").read_bytes())
        make = {}
        for i in "012":                         # 最後のセクタの先頭で区別する
            base[-1024] = ord(i)
            make[f"G_{int(i) + 1}.XDF"] = bytes(base)
        wait = lambda n: ["-04"] * n            # 何も起きないキー (2 フレーム)
        keys = [SPACE, "enter", *wait(900),
                "+e7", "+1f", *wait(40), "-1f", "-e7", *wait(10),               # OPT.2 + 2 (繰り返しが始まる長さ)
                "+e7", "+e1", "+27", *wait(10), "-27", "-e1", "-e7", *wait(10), # SHIFT + OPT.2 + 0
                "+e7", "+22", *wait(5), "-22", "-e7", *wait(10),                # ない番号 (5) は、ただのキー
                "1e", *wait(10), "08", *wait(10), "08", *wait(10),              # 1、排出、排出
                "0f", *wait(10), "+e7", "+1e", *wait(5), "-1e", "-e7", *wait(10),  # 排出禁止にすると入れ替わらない
                "18", *wait(10), "+e7", "+1e", *wait(5), "-1e", "-e7", *wait(10)]  # 許可すると入れ替わる
        r = self.run(name, make=make, press=",".join(keys), frames=420 + 2*len(keys) + 100, **kw)
        lines = r.text.split("sdcheck: watch")[-1].split("\n")
        got = [l.strip() for l in lines if re.match(r"\s*(drive|key)", l)]
        want = ["drive 0: 0", "drive 1: 1", "drive 0: - changed", "drive 0: 2 changed", "drive 1: - changed", "drive 1: 0 changed",
                "key 06", "key 02", "key 13", "drive 0: - changed", "key 13", "drive 0: 2 changed",
                "key 26", "key 02", "key 17", "drive 0: - changed", "drive 0: 1 changed"]
        got = [g for g in got if g not in ("key 70", "key 73")]         # SHIFT と OPT.2 は IOCS がそのまま伝える
        got = [re.sub(" changed", "", g) if i < 2 else g for i, g in enumerate(got)]
        got = [g for i, g in enumerate(got) if got[i+1:i+2] != [g + " changed"]]    # 調べる途中で入れ替わると 2 行になる
        need(got == want, f"{got}")
    def t_swap(self):
        "OPT.2 + 数字でディスクを入れ替える。押している間は空になり、数字はソフトに渡らない"
        self.swap("swap")
    def t_swap_030(self):
        "68030 と IPL ROM 1.3 での入れ替え"
        if ROMS is None: return "ROMS が無い"
        self.swap("swap_030", args=["--ipl", ROMS/"IPLROM30.DAT", "--cpu", "68030", "--clock", "25"], internal=True)
    def t_jump(self):
        "英数字で、その文字で始まる項目へ移る。もう一度押すと次へ、最後の次は先頭へ。無い文字では動かない"
        data = bytes(1232 * 1024)
        make = {f"{n}.XDF": data for n in ("5th", "apple", "Bat", "bee", "cat", "x", *(f"m{i:02}" for i in range(30)))}
        a, b, c, m, x, z, n5 = "04", "05", "06", "10", "1b", "1d", "22"
        for i, (keys, want) in enumerate([([b], "Bat"), ([b, b], "bee"), ([b, b, b], "Bat"), ([c, z], "cat"), ([x, n5], "5th"), ([x, a], "apple"), ([m, m], "m01")]):
            press = [k for key in keys for k in (key, *["-04"] * 8)]
            has(self.run(f"jump{i}", make=make, press=",".join(press), frames=420 + 2*len(press) + 40), rf"> \[ \] {want}\.XDF")
    def t_search(self):
        "/ で検索モード。名前の先頭、途中の順に探す。上下で次の候補、BS、リターン、ESC。範囲の名前のフォルダは、開いた先でも探す"
        data = (SHARED/"HALFLING.XDF").read_bytes()
        make = {f"{n}.XDF": data for n in ("Apple", "Carrot Ace", "Salad", "Space Carrot", "Spy", "Star Fruit", "Super")}
        dirs = {f"{n}.XDF": data for n in ("0-9/2468", "G/Garlic", "G/Grape", "S1 S-Ty-Sor/Salad", "S2 Spa-Syr/Space Carrot", "S2 Spa-Syr/Star Fruit", "Gem 1/x")}
        name = {"/": "38", "<": "2a", "!": "enter", "^": "esc", "+": "down", "-": "up", "_": SPACE, "0": "27"}
        code = lambda c: name.get(c) or (f"{0x1d + int(c):02x}" if c.isdigit() else f"{4 + ord(c) - 97:02x}")
        file = lambda n: rf"> \[ \] {n}\.XDF"
        J = [(make, "/sp", file("Space Carrot"), "SP"), (make, "/spy", file("Spy"), "SPY"), (make, "/star_f", file("Star Fruit"), "STARF"),
             (make, "/car", file("Carrot Ace"), "CAR"), (make, "/car+", file("Space Carrot"), "CAR"), (make, "/car++", file("Carrot Ace"), "CAR"), (make, "/car-", file("Space Carrot"), "CAR"),
             (make, "/ruit", file("Star Fruit"), "RUIT"), (make, "/spy<<u", file("Super"), "SU"), (make, "/spq", file("Space Carrot"), "SP"), (make, "/xq", file("Apple"), ""),
             (make, "+/spy^", file("Carrot Ace"), None), (make, "/spy!", file("Spy"), None), (make, "/spy<<<<", file("Apple"), None), (make, "/spy!s", file("Star Fruit"), None),
             (dirs, "/sp", ">     S2 Spa-Syr/", "SP"), (dirs, "/so", ">     S1 S-Ty-Sor/", "SO"), (dirs, "/ge", ">     Gem 1/", "GE"), (dirs, "/gr", ">     G/", "GR"),
             (dirs, "/24", ">     0-9/", "24"), (dirs, "/st!!", file("Star Fruit"), None), (dirs, "/gr!!", file("Grape"), None), (make, "/spy!!", r"yunkya2", None)]
        def one(i):
            m, keys, want, find = J[i]
            press = [k for c in keys for k in (code(c), *["-04"] * 6)]
            wait = 1100 if "yunkya2" in want else 60 if m is dirs and keys[-1] == "!" else 10
            r = self.run(f"search{i}", make=m, press=",".join(press), frames=420 + 2*len(press) + wait)
            has(r, want)
            need(re.search(rf"find: {find}_ ", r.text) if find is not None else "find:" not in r.text, f"{keys}: 検索の表示が違う")
        with ThreadPoolExecutor(3) as ex:
            list(ex.map(one, range(len(J))))
    def t_search_dir_fail(self):
        "検索で選んだフォルダを開けなかったとき、別の項目に移らない"
        make = {"a big.XDF": bytes(1232 * 1024), "S1 A-Bz/x": b""} | {f"S2 Ba-Bz/{i}": b"" for i in range(101)}
        keys = ["38", *["-04"] * 6, "05", *["-04"] * 6, "down", *["-04"] * 6, "enter", *["-04"] * 6, "enter"]
        r = self.run("search_dir_fail", make=make, press=",".join(keys + ["1b", "-04"] * 250), frames=1500)
        has(r, r"SD:/  ", r">     S2 Ba-Bz/")
    def serial(self, name, steps, **kw):
        "RS-232C で操作する。steps は (送る行, 返事の終わりの正規表現) の並び。返事を全部返す"
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]
        got, err = [], []
        def talk():
            for _ in range(300):
                try: c = socket.create_connection(("127.0.0.1", port), 60); break
                except ConnectionRefusedError: time.sleep(0.05)
            else: err.append("つながらない"); return
            with c:
                buf = b""
                try:
                    for line, end in [(None, r"READY .*\r\n"), *steps]:
                        if line is not None: c.sendall(line.encode())
                        while not (m := re.search(end.encode(), buf)):
                            b = c.recv(4096)
                            if not b: raise OSError(f"{line!r} の返事が {end!r} でない: {buf!r}")
                            buf += b
                        got.append(buf[:m.end()].decode("latin1")); buf = buf[m.end():]
                    while c.recv(4096): pass
                except OSError as e: err.append(str(e))
        th = threading.Thread(target=talk, daemon=True); th.start()
        s = bytearray(kw.pop("sram", self.sram)); s[0x111] = kw.pop("timeout", 30)
        r = self.run(name, sram=bytes(s), keep_timeout=True, args=["--rs232c", f"tcp:{port}", *kw.pop("args", ())], **kw)
        th.join(10)
        (r.dir/"serial.txt").write_text("".join(got))
        need(len(got) == len(steps) + 1, f"{err}")
        return r, got
    def t_serial(self):
        "RS-232C から一覧、フォルダの移動、誤りの返事、起動"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        make = {"D 1/G_1.XDF": x, "D 1/G_2.XDF": x, "D 1/bad.XDF": bytes(len(x)), "a.XDF": x}
        ok, err = r"OK.*\r\n", r"ERR .*\r\n"
        r, g = self.serial("serial", [("hello\r\n\r\nlogin: \rls\r\n", ok), ("\r", r"READY timeout=0 .*\r\n"), ("ERR x\rOK\r", err), ("hello\n", err), ("cd 1\r", err), ("cd nope\r", err), ("boot\r", err), ("boot 0\r", err), ("boot 99999999999\r", err),
            ("x" * 200 + "\r", err), ("cd d 1\r", ok), ("LS\r", ok), ("boot 1 1\r", err), ("boot 1\r", r"ERR not a boot.*READY .*\r\n".replace(".*READY", r"[^\n]*\n[^\n]*READY")), ("cd ..\r", ok), ("cd 0\r", ok), ("bootset 2\r", r"BOOT\r\n")], make=make, frames=4500)
        need(g[1] == "DIR /\r\n0 D D 1\r\n1 F a.XDF\r\nOK 2\r\n", f"{g[2]!r}")
        need(g[12] == "DIR /D 1\r\n0 D ..\r\n1 F bad.XDF\r\n2 F G_1.XDF\r\n3 F G_2.XDF\r\nOK 4\r\n", f"{g[12]!r}")
        need(g[-1] == "LOAD 0 G_1.XDF\r\nLOAD 1 G_2.XDF\r\nBOOT\r\n", f"{g[-1]!r}")
        has(r, r"yunkya2", r"A:\\>")
    def t_serial_boot(self):
        "RS-232C から番号を並べて起動すると、その順にドライブへ入る"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        r, g = self.serial("serial_boot", [("boot 2 0\r", r"BOOT\r\n")], make={f"{n}.XDF": x for n in "abc"}, frames=2200)
        need(g[-1] == "LOAD 0 c.XDF\r\nLOAD 1 a.XDF\r\nBOOT\r\n", f"{g[-1]!r}")
        has(r, r"yunkya2")
    def t_serial_exit(self):
        "RS-232C から通常の起動に進む。何も送らなければ、時間がたつと進む"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        for n, steps in (("serial_exit", [("exit\r", r"NORMAL BOOT\r\n")]), ("serial_none", [("", r"NORMAL BOOT\r\n")]), ("serial_echo", [("\r\nBLUEFD68 READY\r\nlogin: \r\nlsusb\r\n", r"NORMAL BOOT\r\n")])):
            has(self.serial(n, steps, make={"a.XDF": x}, frames=1900, timeout=2)[0], HUMAN)
    def t_serial_xoff(self):
        "XOFF で送信を止められても、メニューは止まらない"
        try: r, _ = self.serial("serial_xoff", [("\x13", "."), ("", "never")], make={"a.XDF": bytes(1232 * 1024)}, frames=2600, timeout=2)
        except AssertionError: pass
        log = (self.out/"serial_xoff/log").read_text()
        need(re.search(HUMAN, log), "通常の起動に進まない")
    def t_serial_fail(self):
        "数字の名前のフォルダ。フォルダを開けないときと読み込みに失敗したときも、キーを待たずに次のコマンドを受ける"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        make = {"a.XDF": x} | {f"big/{i}": b"" for i in range(101)}
        r, g = self.serial("serial_fail", [("cd big\r", r"ERR can't read.*\r\n"), ("ls\r", r"OK 2\r\n"), ("exit\r", r"NORMAL BOOT\r\n")], make=make, frames=3500)
        has(r, HUMAN)
        self.serial("serial_digits", [("cd 1234\r", r"OK /1234\r\n")], make={"1234/a.XDF": x, "b.XDF": x}, frames=1200)
        r, g = self.serial("serial_fail2", [("boot 0\r", r"ERR read error\r\n[^\n]*READY timeout=0.*\r\n"), ("exit\r", r"NORMAL BOOT\r\n")], make={"a.XDF": x}, frames=5000, PIX68K_TOOLBOX_FAIL="100")
        has(r, HUMAN)
    def saved(self, name, env, want, saves, args=(), internal=False):
        "sdwrite.xdf で書き込みを試し、画面の結果と、SD カードのファイルの中身を確かめる"
        x = (BUILD/"sdwrite.xdf").read_bytes()
        y = bytes(len(x))
        new = [bytearray(x), bytearray(y)]
        W = [(0, 0x4c, 1, 8, 1024), (0, 0x28, 0, 3, 8192), (0, 0x29, 0, 1, 100), (0, 0x2a, 1, 7, 1500), None, (1, 0x30, 0, 1, 1024), (0, 0x10, 0, 2, 20480)]
        for i, w in enumerate(W):
            if w and saves[w[0]]:
                d, c, h, r, n = w
                pos = (c*16 + h*8 + r - 1) * 1024
                new[d][pos:pos+n] = bytes((i*37 + j*7 + (j >> 8)) & 255 for j in range(n))
        if saves[0]: new[0][0x20*0x4000+0x2000:0x20*0x4000+0x4000] = b"\xe5" * 8192
        r, g = self.serial(name, [("bootset 0\r", r"BOOT\r\n")], make={"W_1.XDF": x, "W_2.XDF": y}, frames=2600, args=args, internal=internal, **env)
        need(g[-1].count("SAVE") == sum(saves), g[-1])
        has(r, want, "sdcheck: done")
        for i in range(2):
            got = (r.dir/f"shared/W_{i+1}.XDF").read_bytes()
            need(got == new[i], f"ディスク {i} の中身が違う")
    def t_write(self):
        "FD への書き込みが、SD カードのファイルの同じ位置に入る。断られてもやり直す"
        with ThreadPoolExecutor(3) as ex:
            for f in [ex.submit(self.saved, "write_later", dict(PIX68K_TOOLBOX_WRITE="1", PIX68K_TOOLBOX_WFAIL="3"), "write: WWEWEWWDFEE", (1, 1)),   # 書けなかった分は、次に書くときに書く
                      ex.submit(self.saved, "write", dict(PIX68K_TOOLBOX_WRITE="1"), "write: WWWWEWWDFEE", (1, 1)),
                      ex.submit(self.saved, "write_attn", dict(PIX68K_TOOLBOX_WRITE="1", PIX68K_TOOLBOX_ATTN="2"), "write: WWWWEWWDFEE", (1, 1))]: f.result()
    def t_write_off(self):
        "書き込みに対応していないファームでは、メモリだけに書き、ファイルは変わらない"
        self.saved("write_off", {}, "write: WWWWEWWDFEE", (0, 0))
    def t_write_fail(self):
        "SD カードに書けなければ、ソフトにエラーを返す"
        x = (BUILD/"sdwrite.xdf").read_bytes()
        r, g = self.serial("write_fail", [("bootset 0\r", r"BOOT\r\n")], make={"W_1.XDF": x, "W_2.XDF": bytes(len(x))}, frames=2600, PIX68K_TOOLBOX_WRITE="2")
        has(r, "write: EEEEEEEEEEE", "sdcheck: done")
        need((r.dir/"shared/W_1.XDF").read_bytes() == x, "ファイルが変わった")
    def t_eject(self):
        "本体の FD ドライブのディスクを、RS-232C と F1 / F2 で出す。ないときはそう返す"
        x = bytes(1261568)
        self.out.joinpath("real.xdf").write_bytes(b"\x01" + x[1:])
        fd = ["--read-only", "-0", self.out/"real.xdf"]
        ok, no = r"OK\r\n", r"ERR no disk in the real drive (\d)\r\n"
        make = {"a.XDF": x}
        def ser():
            r, g = self.serial("eject", [("eject 1\r", no), ("eject 0\r", ok), ("eject\r", r"ERR usage.*\r\n"), ("eject 2\r", r"ERR usage.*\r\n"), ("ls\r", r"OK 1\r\n"), ("exit\r", r"NORMAL BOOT\r\n")],
                               make=make, frames=1500, args=fd, PIX68K_FDC_TRACE="1")
            need(re.findall(r"FDC 5 (2[0-9A-F])", r.log)[:1] == ["21"], "排出の指示がない")
        def key(k, n, want):
            r = self.run(f"eject_{k}_{n}", make=make, press=k, frames=n, press_after=520, args=fd, PIX68K_FDC_TRACE="1"); has(r, want); return r
        with ThreadPoolExecutor(4) as ex:
            for f in [ex.submit(ser), ex.submit(key, "3a", 500, r"0: disk in +1: no disk"), ex.submit(key, "3a", 640, r"0: no disk +1: no disk"),
                      ex.submit(key, "3b", 640, r"no disk in the real drive 1")]: f.result()
    def blank(self):
        b = bytearray(1261568)
        b[0:98] = b"\x60\x3c\x90BLUEFD68\0\4\1\1\0\2\xc0\0\xd0\4\xfe\2\0\x08\0\2\0".ljust(43, b"\0") + b" " * 11 + b"FAT12   " + b"\x43\xfa\0\x08\x70\x21\x4e\x4f\x60\xfe\x1aThis disk has no system.\0"
        b[1024:1027] = b[3072:3075] = b"\xfe\xff\xff"
        return bytes(b)
    def t_new(self):
        "空のディスクを作る。同じ名前があれば次の番号にし、断るときは何も変えない"
        x, on = bytes(1261568), dict(PIX68K_TOOLBOX_WRITE="1")
        files = lambda r: {str(p.relative_to(r.dir/"shared")): p.read_bytes() for p in (r.dir/"shared").rglob("*") if p.is_file()}
        def make():
            m = {"a.XDF": x, "z.XDF": x, "blank01.xdf": b"x", "sub/a.XDF": x}
            r, g = self.serial("new", [("new\r", r"OK 2 BLANK02.XDF\r\n"), ("new\r", r"OK 3 BLANK03.XDF\r\n"), ("ls\r", r"3 F BLANK03.XDF\r\n4 F z.XDF\r\nOK 5\r\n"),
                                       ("cd sub\r", ".*OK /sub\r\n"), ("new\r", r"OK 2 BLANK01.XDF\r\n"), ("new 1\r", r"ERR usage.*\r\n"), ("exit\r", r"NORMAL BOOT\r\n")], make=m, frames=4000, **on)
            need(files(r) == {**m, "BLANK02.XDF": self.blank(), "BLANK03.XDF": self.blank(), "sub/BLANK01.XDF": self.blank()}, "ファイルの中身が違う")
        def refuse(name, m, err, same=True, **env):
            r, g = self.serial(name, [("new\r", err), ("ls\r", r"OK \d+\r\n"), ("exit\r", r"NORMAL BOOT\r\n")], make=m, frames=3000, **env)
            need(not same or files(r) == m, "ファイルが変わった"); return r
        many = {"a.XDF": x, **{f"f{i}": b"" for i in range(99)}}
        def ui(name, press, frames, *pats):
            r = self.run(name, make={"a.XDF": x, "g_1.XDF": x, "g_2.XDF": x}, press=press, frames=frames, **on); has(r, *pats); return r
        def cancel():
            need(len(files(ui("new_cancel", f"down,{SPACE},3e,w20,esc", 560, r"0: g_1", r"1: g_2"))) == 3, "取り消したのに作った")
        with ThreadPoolExecutor(8) as ex:
            for f in [ex.submit(make), ex.submit(refuse, "new_off", {"a.XDF": x}, r"ERR needs a firmware.*\r\n"),
                      ex.submit(refuse, "new_full", many, r"ERR too many files.*\r\n", **on),
                      ex.submit(refuse, "new_fail", {"a.XDF": x}, r"ERR failed, delete BLANK01.XDF.*\r\n", False, PIX68K_TOOLBOX_NEWFAIL="409600", **on),
                      ex.submit(ui, "new_ask", f"down,{SPACE},3e", 480, r"create a blank disk here\?", r"BLANK01.XDF"), ex.submit(cancel),
                      ex.submit(ui, "new_done", f"down,{SPACE},3e,w20,enter", 900, r"> \[ \] BLANK01.XDF", r"0: g_1", r"1: g_2")]: f.result()
    def t_new_use(self):
        "作った空のディスクに、起動した OS からファイルを書ける。電源を切っても残る"
        x = bytearray((BUILD/"sdwrite.xdf").read_bytes())
        e = x.index(b"AUTOEXECBAT"); c = struct.unpack("<H", x[e+26:e+28])[0]
        bat = b"ECHO OFF\r\nCOPY CONFIG.SYS B:\\\r\nCOPY AUTOEXEC.BAT B:\\\r\nDIR B:\\\r\nECHO DONE\r\n"
        x[(c+9)*1024:(c+10)*1024] = bat.ljust(1024, b"\x1a"); x[e+28:e+32] = struct.pack("<I", len(bat))
        r, g = self.serial("new_use", [("new\r", r"OK 1 BLANK01.XDF\r\n"), ("boot 0 1\r", r"BOOT\r\n")], make={"A.XDF": bytes(x)}, frames=3500, PIX68K_TOOLBOX_WRITE="1")
        has(r, "DONE"); d = (r.dir/"shared/BLANK01.XDF").read_bytes()
        i = d.index(b"AUTOEXECBAT", 5*1024, 11*1024); c, n = struct.unpack("<HI", d[i+26:i+32])
        need(d[(c+9)*1024:(c+9)*1024+n] == bat and d[1024:3072] == d[3072:5120], "書いた内容が違う")
    def t_write_protect(self):
        "読み取り専用のディスクには書かず、読み込んでいる間、残らないことを画面に出す"
        x = (BUILD/"sdwrite.xdf").read_bytes()
        def shown(ro, want):
            for f in range(422, 446, 3):
                r = self.run(f"protect_{ro}_{f}", make={"W.XDF": x}, press="enter", frames=f, PIX68K_TOOLBOX_WRITE="1", readonly=["W.XDF"] * ro)
                if "Loading" in r.text or "1 of 1" in r.text:
                    return has(r, want)
            raise AssertionError("読み込み中の画面がない")
        with ThreadPoolExecutor(3) as ex:
            fs = [ex.submit(shown, 1, r"\n {20,}writes are not saved to SD"), ex.submit(shown, 0, r"\n {20,}writes go to the SD card"),
                  ex.submit(self.saved, "protect", dict(PIX68K_TOOLBOX_WRITE="1", readonly=["W_1.XDF"]), "write: WWWWEWWDFEE", (0, 1))]
            for f in fs: f.result()
    def t_write_roms(self):
        "IPL ROM 1.1、1.2、1.3 (68030 と内蔵 SCSI) での書き込み"
        if ROMS is None: return "ROMS が無い"
        with ThreadPoolExecutor(3) as ex:
            for f in [ex.submit(self.saved, f"write_{n}", dict(PIX68K_TOOLBOX_WRITE="1"), "write: WWWWEWWDFEE", (1, 1), args=["--ipl", ROMS/n, *a], internal=i) for n, a, i in
                      (("IPLROMXV.DAT", [], False), ("IPLROMCO.DAT", [], False), ("IPLROM30.DAT", ["--cpu", "68030", "--clock", "25"], True))]: f.result()
    def t_blank(self):
        "3 分間操作がないと画面を暗くする。キーで戻り、そのキーでは起動しない"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        s = bytearray(self.sram); s[0x111] = 0
        kw = dict(sram=bytes(s), make={"a.XDF": x}, keep_timeout=True)
        lit = lambda r: any((r.dir/"o.ppm").read_bytes()[20:])
        def before(): need(lit(self.run("blank0", frames=9000, **kw)), "早く暗くなった")
        def dark(): need(not lit(self.run("blank1", frames=11500, **kw)), "暗くならない")
        def wake():
            r = self.run("blank2", frames=11900, press="enter", press_after=11500, **kw)
            need(lit(r), "明るくならない"); has(r, r"> \[ \] a\.XDF", "FD boot menu")
        def boot():
            r = self.run("blank3", frames=13500, press="enter,"+"-04,"*60+"enter", press_after=11500, **kw)
            need(lit(r), "明るくならない"); has(r, "yunkya2")
        with ThreadPoolExecutor(4) as ex:
            for f in [ex.submit(f) for f in (before, dark, wake, boot)]: f.result()
    def t_sjis(self):
        "名前を Shift_JIS で返すファームなら、日本語のフォルダを開いて起動できる。標準のファームでは ? になる"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        make = {f"ゲーム/ソース表_{n}.XDF": x for n in "12"} | {"ゲーム/とてもとても長い日本語の名前がついている.XDF": x, "z.XDF": x}
        r = self.run("sjis", make=make, press="enter,"+"-04,"*30+"down,down,"+SPACE, frames=900, PIX68K_TOOLBOX_SJIS="1")
        has(r, r"\(3 disks\)", r"\[0\] \S+_1\.XDF", r"\[1\] \S+_2\.XDF")
        r = self.run("sjis_boot", make=make, press="enter,"+"-04,"*30+"down,down,enter", PIX68K_TOOLBOX_SJIS="1")
        has(r, r"yunkya2", r"A:\\>")
        has(self.run("sjis_std", make=make, frames=600, keep_timeout=True), r">     \?\?\?/", r"\[ \] z\.XDF")
    def t_search_hold(self):
        "検索でリターンや ESC を押し続けても、起動しない"
        make = {f"{n}.XDF": bytes(1232 * 1024) for n in ("Apple", "Spy")}
        for n, k, want in (("hold_ret", "28", "Spy"), ("hold_esc", "29", "Apple")):
            keys = ["38", *["-04"] * 6, "16", *["-04"] * 6, "+" + k, *["-04"] * 60, "-" + k]
            has(self.run(n, make=make, press=",".join(keys), frames=420 + 2*len(keys) + 40), rf"> \[ \] {want}\.XDF")
    def t_one_cursor(self):
        "描画が追いつかない速さで操作しても、古いカーソルが残らない"
        r = self.run("one_cursor", make={f"{n}.XDF": bytes(1232 * 1024) for n in "abcd"}, press=f"{SPACE},down,{SPACE},down", frames=520)
        has(r, r"\[0\] a\.XDF", r"\[1\] b\.XDF")
        got = re.findall(r"^  > .*?XDF", r.text, re.M)
        need(got == ["  > [ ] c.XDF"], f"{got}")
    def t_repeat(self):
        "押し続けたあと離すと、すぐ止まる (たまったキーで動き続けない)"
        data = bytes(1232 * 1024)
        make = {f"{i:02}.XDF": data for i in range(90)}
        at = []
        for n, after in (("repeat", 12), ("repeat2", 300)):     # 離してから見るまでのフレーム数
            keys = ["+51", *["-04"] * 60, "-51"]
            r = self.run(n, make=make, press=",".join(keys), frames=420 + 2*len(keys) + after)
            at.append(int(re.search(r"> \[ \] (\d\d)\.XDF", r.text)[1]))
        need(at[0] == at[1] and at[0] > 5, f"離した直後 {at[0]}、そのあと {at[1]}")
    def t_repeat_dir(self):
        "リターンを押し続けても、開いた先のフォルダに進んだり起動したりしない"
        data = (SHARED/"HALFLING.XDF").read_bytes()
        keys = ["+28", *["-04"] * 60, "-28", *["-04"] * 5, "down"]
        r = self.run("repeat_dir", make={"D/A.XDF": data}, press=",".join(keys), frames=420 + 2*len(keys) + 60)
        has(r, r"SD:/D/", r"> \[ \] A\.XDF")
    def t_dir_list(self):
        "フォルダは先に出る。開くと中身が、戻ると出てきたフォルダが選ばれる"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        make = {"a.xdf": x, "D1/p.xdf": x, "D2/q.xdf": x, "D2/sub/r.xdf": x}
        r = self.run("dir_top", make=make, press="up,down", frames=500)
        has(r, r"SD:/  \(.*1 disks\)", r">     D1/.*\n\s+D2/.*\n\s+\[ \] a\.xdf")
        r = self.run("dir_open", make=make, press="down,enter", frames=500)
        has(r, r"SD:/D2/  \(.*1 disks\)", r">     \.\./.*\n\s+sub/.*\n\s+\[ \] q\.xdf")
        r = self.run("dir_back", make=make, press="down,enter,down,enter,left", frames=600)
        has(r, r"SD:/D2/  ", r">     sub/")
        r = self.run("dir_back2", make=make, press=",".join(["down", "enter", *["-04"] * 20, "enter"]), frames=600)
        has(r, r"SD:/  ", r">     D2/")
    def t_dir_boot(self):
        "2 段目のフォルダの組を起動する。1 段目に同じ名前があっても混ざらない"
        d = [(BUILD/"sdcheck0.xdf").read_bytes(), (SHARED/"HALFLING.XDF").read_bytes()]
        make = {"A/B/G (Disk A).hdm": d[0], "A/B/G (Disk B).hdm": d[1], "A/G (Disk B).hdm": d[0], "G (Disk B).hdm": d[0]}
        r = self.run("dir_boot", make=make, press="enter,down,enter,down,enter", frames=2700)
        has(r, "sdcheck: done", "range: REEEEE", *(rf"drive {i}: crc32 {zlib.crc32(x):08X}" for i, x in enumerate(d)))
    def t_dir_many(self):
        "101 個以上あるフォルダはメッセージを出して元に戻る。100 個なら読める"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        make = {f"big/{i}": b"" for i in range(101)} | {f"full/{i:03}.xdf": x if i > 97 else b"" for i in range(100)}
        r = self.run("dir_many", make=make, press="enter"+",a"*500, frames=1500)
        has(r, r"SD:/  ", r">     big/", r"full/")
        r = self.run("dir_full", make=make, press="down,enter,up", frames=600)
        has(r, r"SD:/full/  \(.*2 disks\)", r"> \[ \] 099\.xdf")
    def t_dir_long(self):
        "長すぎるパスと、切れているかもしれない 32 バイトの名前は開かずに戻る"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        r = self.run("dir_long", make={f"{'a'*31}/{'b'*31}/x.xdf": x}, press="enter,down,enter"+",a"*250, frames=1000)
        has(r, r"SD:/a{31}/", r">     b{31}/")
        r = self.run("dir_long2", make={f"{'c'*40}/x.xdf": x}, press="enter", frames=560)
        has(r, "folder name is too long")
    def t_dir_old(self):
        "古いファームでは、フォルダは出ない"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        r = self.run("dir_old", make={"D1/p.xdf": x, "a.xdf": x}, press="up", frames=500, PIX68K_TOOLBOX_OLD="1")
        has(r, r"SD:/  \(.*1 disks\)", r"> \[ \] a\.xdf"); need("D1" not in r.text, "フォルダが出た")
    def t_corrupt(self):
        "本体が壊れていたら、メニューを出さずに通常の起動に進む"
        s = bytearray(self.sram); s[0x400] ^= 1
        s[8:12] = struct.pack(">I", 9*MB); s[0x112:0x11a] = struct.pack(">II", 12*MB, 9*MB)
        r = self.run("corrupt", files=["HALFLING.XDF"], sram=bytes(s), frames=1600)
        has(r, HUMAN)
        need(u32(r.after, 8) == 12*MB, "本体が壊れているとメモリ容量が戻らない")
    def t_corrupt_length(self):
        "本体の長さが壊れていても、通常の起動に進む"
        for n in (0, 0x3eff, 0xffffffff):
            s = bytearray(self.sram); s[0x11a:0x11e] = struct.pack(">I", n)
            has(self.run(f"corrupt_length_{n:x}", files=["HALFLING.XDF"], sram=bytes(s), frames=1600), HUMAN)
    def t_stopped(self):
        "前回 SCSI の処理中に止まっていたら、1 回だけメニューを飛ばす"
        s = bytearray(self.sram); s[0x123] = 10
        r = self.run("stopped", files=["HALFLING.XDF"], sram=bytes(s), frames=1500, keep_timeout=True)
        has(r, HUMAN)
        need(r.after[0x123] == 11, f"結果 {r.after[0x123]}")
        r = self.run("stopped2", files=["HALFLING.XDF"], sram=r.after, frames=500, press="up")
        has(r, "1 disks")
    def t_not_bootable(self):
        "起動できない XDF なら通常の起動に進み、メモリ容量は変えない"
        r = self.run("not_bootable", sram=self.auto("DATA.XDF"), make={"DATA.XDF": bytes(1232*1024)}, frames=1900)
        has(r, HUMAN)
        need(r.after[0x123] == 12 and u32(r.after, 8) == self.mem, f"結果 {r.after[0x123]}")
    def t_mem_changed(self):
        "減らしたあとにほかで変更されたメモリ容量には触らない"
        s = bytearray(self.sram)
        s[8:12] = struct.pack(">I", 8*MB); s[0x112:0x11a] = struct.pack(">II", 12*MB, 9*MB)
        r = self.run("mem_changed", files=["HALFLING.XDF"], sram=bytes(s), press="esc", frames=1600)
        has(r, HUMAN)
        need(u32(r.after, 8) == 8*MB and u32(r.after, 0x112) == 0, "変更された")
    def t_restore_cmd(self):
        "bluefd68 -r で、減らしたメモリ容量が戻る (メニューを通らずに起動したとき)"
        s = bytearray(self.sram); s[0x18:0x1a] = b"\0\0"
        s[8:12] = struct.pack(">I", 9*MB); s[0x112:0x11a] = struct.pack(">II", 12*MB, 9*MB)
        r = self.run("restore_cmd", hds=self.restore_hds, sram=bytes(s), frames=1700)
        need(u32(r.after, 8) == 12*MB and u32(r.after, 0x112) == 0, "戻っていない")
    def auto(self, *names, once=0):
        s = bytearray(self.sram)
        s[0x122] = once
        for i, n in enumerate(names):
            s[0x124+34*i:0x124+34*(i+1)] = n.encode().ljust(34, b"\0")
        return bytes(s)
    def t_auto(self):
        "2 枚を自動起動し、全部のトラックを読んだ CRC が元の XDF と合う。設定は残る"
        d = [(BUILD/"sdcheck0.xdf").read_bytes(), (SHARED/"HALFLING.XDF").read_bytes()]
        r = self.run("auto", sram=self.auto("check.xdf", "SECOND.XDF"), frames=2500,
                     make={"CHECK.XDF": d[0], "second.xdf": d[1], "A.XDF": d[1]})
        has(r, "sdcheck: done", "range: REEEEE", *(rf"drive {i}: crc32 {zlib.crc32(x):08X}" for i, x in enumerate(d)))
        need(r.after[0x123] == 1 and r.after[0x124:0x12d] == b"check.xdf", "結果か設定が違う")
    def t_auto_missing(self):
        "自動起動の XDF が無ければ通常の起動に進む"
        r = self.run("auto_missing", sram=self.auto("NONE.XDF"), files=["HALFLING.XDF"], frames=1700)
        has(r, HUMAN)
        need(r.after[0x123] == 7, f"結果 {r.after[0x123]}")
    def t_auto_manual_fail(self):
        "自動起動を設定していても、自分で選んだディスクの起動に失敗したらメニューに戻る"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        r = self.run("auto_manual_fail", sram=self.auto("a.XDF"), make={"a.XDF": x, "bad.XDF": bytes(len(x))}, press=",".join(["down", "enter", *["-04"] * 250, "x", *["-04"] * 30, "x"]), frames=1150)
        has(r, r"FD boot menu", r"\[ \] bad\.XDF")
    def t_auto_folder_fail(self):
        "自動起動を設定し、RS-232C でフォルダを移ってから起動に失敗しても、カーソルが一覧の外に出ない"
        x = (SHARED/"HALFLING.XDF").read_bytes()
        r, g = self.serial("auto_folder_fail", [("cd D\r", r"OK /D\r\n"), ("boot 1\r", r"ERR not a boot[^\n]*\n[^\n]*READY timeout=0.*\r\n"), ("ls\r", r"OK 2\r\n")],
            sram=self.auto("z9.XDF"), make={"D/bad.XDF": bytes(len(x))} | {f"z{i}.XDF": x for i in range(10)}, frames=1500)
        has(r, r"> +\.\./")
    def t_recover_install(self):
        "組み込みや取り外しの途中で止まった SRAM からでも、取り外せる"
        for n, boot in (("recover1", self.orig[0x10:0x14]), ("recover2", self.sram[0x10:0x14])):
            s = bytearray(self.sram); s[0x18:0x1a] = self.orig[0x18:0x1a]; s[0x10:0x14] = boot
            r = self.run(n, hds=self.uninst_hds, sram=bytes(s), frames=1700, keep_timeout=True)
            need(not any(r.after[0x100:0x4000]) and all(r.after[o:o+k] == self.orig[o:o+k] for o, k in ((8, 4), (0x10, 4), (0x18, 2), (0x2d, 1))), f"{n}: 取り外せない")
    def t_broken_mem(self):
        "控えたメモリ容量が壊れていたら、その値を書き込まない"
        s = bytearray(self.sram); s[0x112:0x116] = b"\x12\x34\x56\x78"; s[0x116:0x11a] = s[8:12]
        r = self.run("broken_mem", sram=bytes(s), files=["HALFLING.XDF"], press="esc", frames=1700)
        has(r, HUMAN); need(u32(r.after, 8) == self.mem, f"{u32(r.after, 8):#x}")
    def t_auto_read_error(self):
        "自動起動で読めなければ、キーを待たずに通常の起動に進む"
        r = self.run("auto_read_error", sram=self.auto("HALFLING.XDF"), files=["HALFLING.XDF"], frames=2300, PIX68K_TOOLBOX_FAIL="100")
        has(r, HUMAN)
        need(r.after[0x123] == 9 and u32(r.after, 8) == self.mem, f"結果 {r.after[0x123]}")
    def t_auto_once(self):
        "bluefd68 -n で設定 → 1 回だけ起動 → シリアルに CRC → 再起動 → 通常の起動。キー操作なし"
        r = self.run("auto_once_set", hds=self.once_hds, press="esc", files=["HALFLING.XDF"], frames=1800)
        need(r.after[0x122] == 1 and r.after[0x124:0x12f] == b"sdcheck.xdf", "設定されていない")
        data = (BUILD/"sdcheck.xdf").read_bytes()
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]
        got = []
        def listen():
            for _ in range(300):
                try:
                    with socket.create_connection(("127.0.0.1", port), 60) as c:
                        while (b := c.recv(4096)): got.append(b)
                    return
                except ConnectionRefusedError: time.sleep(0.1)
                except OSError: return
        th = threading.Thread(target=listen, daemon=True); th.start()
        r = self.run("auto_once", sram=r.after, make={"SDCHECK.XDF": data}, frames=3600, args=["--rs232c", f"tcp:{port}"])
        th.join(5)
        serial = b"".join(got).decode("latin1")
        (r.dir/"serial.txt").write_text(serial)
        has(r, HUMAN)
        need(u32(r.after, 8) == self.mem and r.after[0x122] == 0 and r.after[0x124] == 0 and r.after[0x123] == 2,
             f"再起動後の SRAM が違う (結果 {r.after[0x123]})")
        need(f"drive 0: crc32 {zlib.crc32(data):08X}" in serial and "sdcheck: done" in serial, f"シリアルの出力 {serial!r}")
    def t_status(self):
        "bluefd68 -s の表示"
        s = bytearray(self.auto("A.XDF", "B.XDF")); s[0x18:0x1a] = b"\0\0"; s[0x123] = 9
        has(self.run("status", hds=self.status_hds, sram=bytes(s), frames=1700, keep_timeout=True),
            r"SCSI ROM: EA0020, IOCS: EA0440 \[48E7 5062 ", r"auto boot: \[A\.XDF\] \[B\.XDF\]", "last result: read error", "memory size: C00000, timeout: 10")
    def t_uninstall(self):
        "取り外すと、起動の設定が組み込む前に戻る"
        r = self.run("uninstall", hds=self.uninst_hds, frames=1900, files=["HALFLING.XDF"])
        for o, n in ((8, 4), (0x10, 4), (0x18, 2), (0x2d, 1)):
            need(r.after[o:o+n] == self.orig[o:o+n], f"$ED{o:04X} が {r.after[o:o+n].hex()} (元は {self.orig[o:o+n].hex()})")
        need(not any(r.after[0x100:0x4000]), "メニューの残りがある")
    def t_human(self):
        "Human68k の FD で、減らした容量が使われる"
        if not (SHARED/"HUMAN302.XDF").exists(): return "HUMAN302.XDF が無い"
        r = self.run("human", files=["HUMAN302.XDF"], press="enter", frames=2600)
        has(r, r"Human68k|Hudson")
    def t_two_disks(self):
        "2 枚組のゲーム (結果は画面 two_disks/o.ppm を見る)"
        if not (SHARED/"GAME1.XDF").exists(): return "GAME1.XDF が無い"
        r = self.run("two_disks", files=["GAME1.XDF", "GAME2.XDF"], press=f"{SPACE},down,{SPACE},enter", frames=3000)
        need(u32(r.after, 8) == self.mem - 3*MB, f"メモリ容量 {u32(r.after, 8):#x}")
    def rom(self, name, file, *args, **kw):
        if ROMS is None: return "ROMS が無い"
        r = self.run(name, files=["HALFLING.XDF"], press="enter", frames=1700, args=["--ipl", ROMS/file, *args], **kw)
        has(r, r"yunkya2", r"A:\\>")
    def t_ipl11(self): "IPL ROM 1.1"; return self.rom("ipl11", "IPLROMXV.DAT")
    def t_ipl12(self): "IPL ROM 1.2"; return self.rom("ipl12", "IPLROMCO.DAT")
    def t_ipl13_internal(self):
        "IPL ROM 1.3 と 68030、内蔵 SCSI"
        return self.rom("ipl13_internal", "IPLROM30.DAT", "--cpu", "68030", "--clock", "25", internal=True)

def make_hds(out, name, bat):
    hds, b = out/f"{name}.hds", out/f"{name}.bat"
    shutil.copy(KIT/"test.hds", hds)
    b.write_bytes(bat)
    for c in ([KIT/"hdsadd.py", hds, "BLUEFD68.X", BUILD/"bluefd68.x"], [KIT/"setauto.py", hds, b]):
        subprocess.run([sys.executable, *map(str, c)], check=True, stdout=subprocess.DEVNULL)
    return hds

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", default="bluefd68_test.out")
    ap.add_argument("-j", type=int, default=12)
    ap.add_argument("names", nargs="*")
    a = ap.parse_args()
    if not (PIX68K and KIT and SHARED):
        sys.exit(__doc__)
    out = Path(a.o).resolve()
    if out.exists():
        need((out/".bluefd68_test").exists() or not any(out.iterdir()), f"{out} は試験の出力先ではない")
        shutil.rmtree(out)
    out.mkdir(parents=True); (out/".bluefd68_test").touch()
    inst = make_hds(out, "inst", b"ECHO OFF\r\nA:\\BLUEFD68.X -i10\r\nECHO DONE\r\n")
    uninst = make_hds(out, "uninst", b"ECHO OFF\r\nA:\\BLUEFD68.X -u\r\nECHO DONE\r\n")
    restore = make_hds(out, "restore", b"ECHO OFF\r\nA:\\BLUEFD68.X -r\r\nECHO DONE\r\n")
    once = make_hds(out, "once", b"ECHO OFF\r\nA:\\BLUEFD68.X -n sdcheck.xdf\r\nECHO DONE\r\n")
    status = make_hds(out, "status_", b"ECHO OFF\r\nA:\\BLUEFD68.X -s\r\nECHO DONE\r\n")
    base = make_hds(out, "base", b"ECHO OFF\r\nVER\r\n")
    r = Run(out/"install", inst, (KIT/"s0.dat").read_bytes(), frames=1700)
    need(u16(r.after, 0x18) == 0xb000 and u32(r.after, 0x10) == 0xed0100 and r.after[0x100] == 0x60, "組み込みに失敗した")
    t = Tests(out, base, r.after, uninst, restore, once, status)
    names = a.names or [n[2:] for n in dir(t) if n.startswith("t_")]
    def one(n):
        f = getattr(t, "t_" + n)
        try:
            skip = f()
            return ("SKIP" if skip else "PASS"), n, f.__doc__ + (f" ({skip})" if skip else "")
        except Exception as e:
            return "FAIL", n, f"{f.__doc__}: {e}"
    fail = 0
    with ThreadPoolExecutor(a.j) as ex:
        for s, n, m in ex.map(one, names):
            print(s, n, "-", m, flush=True)
            fail += s == "FAIL"
    sys.exit(1 if fail else 0)

if __name__ == "__main__":
    main()
