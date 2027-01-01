#!/usr/bin/env python3
"""Longest register-to-register logic path of each module, mapped to ASAP7 (an open 7 nm cell library).

  python3 synth/asap7_timing.py [--work DIR] [--limit PS] [module ...]

Needs Yosys with the slang SystemVerilog reader (the OSS CAD Suite has both; YOSYS=path/to/yosys).
Downloads the ASAP7 liberty files into the work folder on first use.

Each module is mapped by itself, so a path is what lies between two registers of one module, or
between a register and the module's ports. Cells only: no wires, clock-to-output or setup time.
Memories of 100 words or more are left out, as SRAM macros would be. With --limit, exits with an
error if any path is longer than that many picoseconds.
"""
import collections, gzip, hashlib, json, os, re, subprocess, sys, time, urllib.request

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
args = sys.argv[1:]
def opt(name, default):
    if name in args:
        i = args.index(name); v = args[i + 1]; del args[i:i + 2]; return v
    return default
WORK = os.path.abspath(opt("--work", os.path.join(REPO, "obj_dir", "asap7")))
LIMIT = float(opt("--limit", "0"))
TOP = opt("--top", "bwgfgpu_top")
Y = os.environ.get("YOSYS", "yosys")
os.makedirs(os.path.join(WORK, "lib"), exist_ok=True)
os.chdir(WORK)

BASE = "https://raw.githubusercontent.com/The-OpenROAD-Project/OpenROAD-flow-scripts/master/flow/platforms/asap7/lib/NLDM/asap7sc7p5t_"
for f in ("AO_RVT_TT_nldm_211120.lib.gz", "INVBUF_RVT_TT_nldm_220122.lib.gz", "OA_RVT_TT_nldm_211120.lib.gz",
          "SIMPLE_RVT_TT_nldm_211120.lib.gz", "SEQ_RVT_TT_nldm_220123.lib"):
    out = "lib/" + f.removesuffix(".gz")
    if not os.path.exists(out):
        data = urllib.request.urlopen(BASE + f).read()
        open(out, "wb").write(gzip.decompress(data) if f.endswith(".gz") else data)
LIBS = " ".join("-liberty lib/" + f for f in sorted(os.listdir("lib")) if f.endswith(".lib"))

def yosys(script, log, limit=None):
    p = subprocess.Popen([Y, "-m", "slang", "-q", "-l", log, "-p", script], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                         start_new_session=True, text=True)
    try:
        err = p.communicate(timeout=limit)[1]
        return p.returncode, err
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, 9); p.wait()          # ABC is a child of Yosys
        return -9, "time limit"

rtl = sorted(os.path.join(d, f) for d, _, fs in os.walk(os.path.join(REPO, "rtl")) for f in fs if f.endswith(".sv"))
stamp = max(os.path.getmtime(f) for f in rtl)
if not os.path.exists("gpu.json") or os.path.getmtime("gpu.json") < stamp:
    rc, err = yosys(f"read_slang --keep-hierarchy -DSYNTHESIS --top {TOP} {' '.join(rtl)}; proc; opt -fast; memory -nomap; opt -fast; "
                    "write_json gpu.json; write_rtlil gpu.il", "elaborate.log")
    if rc: sys.exit("elaboration failed:\n" + err[-2000:])
# the modules of the elaborated design; instances with the same contents are mapped once
mods = json.load(open("gpu.json"))["modules"]
count, first, cache = collections.Counter(), {}, {}
for name, mod in mods.items():
    base = name.split("$")[0]
    cells = sorted(c["type"].split("$bwgfgpu_top")[0] + json.dumps({k: v for k, v in c.get("parameters", {}).items() if k != "MEMID"}, sort_keys=True) for c in mod["cells"].values())
    key = base + "_" + hashlib.sha1("".join(cells).encode()).hexdigest()[:10]
    count[key] += 1
    first.setdefault(key, (base, name, len(cells)))
try: cache = json.load(open("results.json"))
except Exception: pass

# Restructuring by ABC suits control logic. The second script leaves arithmetic as Yosys built it.
ABC = ("+strash;&get,-n;&dch,-f;&nf;&put;buffer,-c;topo;upsize,{D};dnsize,{D};stime,-p",
       "+strash;&get,-n;&nf;&put;buffer,-c;topo;upsize,{D};dnsize,{D};stime,-p")
rows = []
for key, (base, name, _) in sorted(first.items(), key=lambda kv: kv[1][2]):
    if args and base not in args: continue
    if key not in cache:
        best, err = None, ""
        pick = "\\" + re.sub(r"[\[\]]", "?", name)
        for n, abc in enumerate(ABC):
            log = f"{key}.{n}.log"
            rc, err = yosys(f"""read_rtlil gpu.il; select -none; select ={pick}; write_rtlil -selected {key}.il; design -reset; read_rtlil {key}.il
                opt_expr -mux_undef; wreduce; peepopt; opt -full; wreduce; opt
                select -set bigmem t:$mem_v2 r:SIZE>=100 %i
                chtype -set BIGMEM @bigmem
                memory_map; opt -fast; booth; alumacc; opt -fast; techmap -map +/choices/kogge-stone.v; techmap; opt -fast
                dfflegalize -cell $_DFF_P_ x -cell $_DFFSR_PNN_ x -cell $_DLATCH_P_ x
                opt -fast; dfflibmap {LIBS}; opt_clean
                abc -D 2500 {LIBS} -script "{abc}"
                opt_clean; tee -o {key}.{n}.stat stat {LIBS}""", log, 1500)
            out = open(log, errors="replace").read() if os.path.exists(log) else ""
            d = re.findall(r"Delay = *([\d.]+) ps", out)
            if not rc and not d and "ABC" not in out: best = [0.0, 0.0, "", ""]; break       # nothing but memory
            if rc or not d: continue
            ends = re.findall(r"Start-point = \S+ \((.*?)\)\.\s+End-point = \S+ \((.*?)\)\.", out)
            area = re.findall(r"Chip area for .*?: ([\d.]+)", open(f"{key}.{n}.stat").read())
            r = [float(d[-1]), float(area[-1]) if area else 0.0, ends[-1][0] if ends else "", ends[-1][1] if ends else ""]
            if best is None or r[0] < best[0]: best = r
        if best is None:
            print(f"{base:24} failed: {(err.strip().splitlines() or ['no result'])[-1]}", flush=True); rows.append((base, 1e9)); continue
        cache[key] = best
        json.dump(cache, open("results.json", "w"), indent=1)
    d, area, start, end = cache[key]
    print(f"{base:24} x{count[key]:<2} {d:8.0f} ps {area:10.0f} um2   {start[:34]} -> {end[:34]}", flush=True)
    rows.append((base, d))
worst = max(rows, key=lambda r: r[1])
print(f"slowest: {worst[0]}, {worst[1]:.0f} ps")
if LIMIT and worst[1] > LIMIT:
    sys.exit(f"over the limit of {LIMIT:.0f} ps: " + ", ".join(f"{n} {d:.0f}" for n, d in rows if d > LIMIT))
