#!/usr/bin/env python3
"""Place and route one block on ASAP7 and report its timing with wires.

  python3 synth/asap7_pnr.py BLOCK [--period PS] [--util PERCENT] [--corner TT|SS|FF] [--vt R,L,SL] [--route] [--work DIR]

BLOCK is a module of the GPU, such as tile_rasterizer; its sub-blocks are flattened into it.
Needs Yosys with the slang reader (YOSYS=...), the `openroad` Python package (pip install openroad;
OPENROAD_PYTHON=path/to/python that has it) and a copy of OpenROAD-flow-scripts' flow/platforms/asap7
(ASAP7=...). Run synth/asap7_timing.py first: this uses its elaborated design.

Steps: map to cells, floorplan with a power grid, place, size, clock tree, repair timing, global
route, repair against the routed wire lengths. With --route, also detailed route and extraction.
Memories of 100 words or more become ports of the block, as SRAM macros beside it would be.
--corner picks the library corner (SS: slow transistors, 0.63 V, 100 C). --vt builds the
block from cells of another threshold voltage (R regular, L low, SL super-low: faster and leakier).
Each run also writes the block as a macro (blk.lef) with a timing model (blk.lib) for synth/asap7_top.py.
"""
import json, os, re, subprocess, sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
args = sys.argv[1:]
def opt(name, default):
    if name in args:
        i = args.index(name); v = args[i + 1]; del args[i:i + 2]; return v
    return default
def flag(name):
    if name in args: args.remove(name); return True
    return False
WORK = os.path.abspath(opt("--work", os.path.join(REPO, "obj_dir", "asap7")))
PERIOD, UTIL, ROUTE = float(opt("--period", "2773")), float(opt("--util", "45")), flag("--route")
CORNER, VT = opt("--corner", "TT"), opt("--vt", "R")
Y = os.environ.get("YOSYS", "yosys")
PY = os.environ.get("OPENROAD_PYTHON", sys.executable)
P = os.path.abspath(os.environ.get("ASAP7", os.path.join(WORK, "asap7")))
block = args[0]
syn = os.path.join(WORK, "pnr_" + block)                 # the netlist is shared by every corner
out = syn if (CORNER, VT) == ("TT", "R") else f"{syn}_{CORNER}_{VT}"
os.makedirs(syn, exist_ok=True); os.makedirs(out, exist_ok=True)
os.chdir(WORK)
LIBS = " ".join("-liberty lib/" + f for f in sorted(os.listdir("lib")) if f.endswith(".lib"))
DONT = "-dont_use *x1p*_ASAP7* -dont_use *xp*_ASAP7* -dont_use SDF* -dont_use ICG*"

def yosys(script, log):
    r = subprocess.run([Y, "-m", "slang", "-q", "-l", log, "-p", script], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if r.returncode: sys.exit(f"yosys failed, see {log}:\n{r.stderr[-1500:]}")

net = f"{syn}/net.v"
if not os.path.exists(net) or os.path.getmtime(net) < os.path.getmtime("gpu.il"):
    name = next(n for n in json.load(open("gpu.json"))["modules"] if n.split("$")[0] == block)
    yosys(f"read_rtlil gpu.il; hierarchy -top {chr(92)}{name}; rename -top blk; flatten; opt -fast; write_json {syn}/flat.json; write_rtlil {syn}/flat.il", f"{syn}/flatten.log")
    # a large memory goes, and each of its connections becomes a port of the block
    flat = json.load(open(f"{syn}/flat.json")); mod = flat["modules"]["blk"]; n = 0
    for cname, c in list(mod["cells"].items()):
        if c["type"] != "$mem_v2" or int(c["parameters"]["SIZE"], 2) < 100: continue
        for port, d in (("RD_EN", "output"), ("RD_ADDR", "output"), ("RD_DATA", "input"), ("WR_EN", "output"), ("WR_ADDR", "output"), ("WR_DATA", "output")):
            mod["ports"][f"mem{n}_{port}"] = {"direction": d, "bits": c["connections"][port]}
        del mod["cells"][cname]; n += 1
    json.dump(flat, open(f"{syn}/flat2.json", "w"))
    print(f"{block}: {n} large memories become ports", flush=True)
    # the RTLIL format keeps the name counter, so it is preferred when nothing had to change
    load = f"read_json {syn}/flat2.json" if n else f"read_rtlil {syn}/flat.il"
    best = None
    # No buffering or sizing in ABC. Without knowing where the cells are, it drove one net of thousands of
    # loads with a chain of fifty buffers, and every link of that chain later cost a wire. OpenROAD-flow-scripts'
    # own recipe (rebuild for depth, buffer, let OpenROAD remove the buffers) came out 1 ns slower here.
    for k, abc in enumerate(("+strash;&get,-n;&dch,-f;&nf;&put;topo;stime,-p",)):
        yosys(f"""{load}; hierarchy -top blk
            opt_expr -mux_undef; wreduce; peepopt; opt -full; wreduce; opt
            memory_map; opt -fast; booth; alumacc; opt -fast; techmap -map +/choices/kogge-stone.v; techmap; opt -fast
            dfflegalize -cell $_DFF_P_ x -cell $_DFFSR_PNN_ x -cell $_DLATCH_P_ x
            opt -fast; dfflibmap {LIBS} {DONT}; opt_clean
            autoname t:*DFF*   # registers take the names of their signals, for the reports
            abc -D {PERIOD:.0f} {LIBS} {DONT} -script "{abc}"
            opt_clean; setundef -zero; hilomap -singleton -hicell TIEHIx1_ASAP7_75t_R H -locell TIELOx1_ASAP7_75t_R L
            opt_clean -purge
            tee -o {syn}/stat{k}.txt stat {LIBS}
            write_verilog -noattr -noexpr -nohex -nodec {syn}/net{k}.v""", f"{syn}/map{k}.log")
        d = float(re.findall(r"Delay = *([\d.]+) ps", open(f"{syn}/map{k}.log", errors="replace").read())[-1])   # unbuffered: only to pick one
        if best is None or d < best[0]: best = (d, k)
    os.replace(f"{syn}/net{best[1]}.v", net)

if VT != "R":                                             # the same netlist in the other cells
    open(f"{out}/net.v", "w").write(open(net).read().replace("_ASAP7_75t_R", "_ASAP7_75t_" + VT))
    net = f"{out}/net.v"
drv = f"""
import math, openroad
from openroad import odb
P = {P!r}
tech = openroad.Tech()
tech.readLef(P + "/lef/asap7_tech_1x_201209.lef")
for vt in [{VT!r}]:
    tech.readLef(P + "/lef/asap7sc7p5t_28_" + vt + "_1x_220121a.lef")
    for f in ("AO_xVT_c_nldm_211120.lib.gz", "INVBUF_xVT_c_nldm_220122.lib.gz", "OA_xVT_c_nldm_211120.lib.gz",
              "SIMPLE_xVT_c_nldm_211120.lib.gz", "SEQ_xVT_c_nldm_220123.lib"):
        tech.readLiberty(P + "/lib/NLDM/asap7sc7p5t_" + f.replace("x", vt).replace("_c_", "_{CORNER}_"))
d = openroad.Design(tech)
d.evalTclString("suppress_message STA 1212")      # ASAP7's adders have output-to-output arcs on purpose
d.readVerilog({net!r}); d.link("blk")
# a square core with the cells filling UTIL percent of it, and 1 um around
area = sum(i.getMaster().getWidth() * i.getMaster().getHeight() for i in d.getBlock().getInsts())
fp = d.getFloorplan(); site = fp.findSite("asap7sc7p5t")
side = int(math.sqrt(area / ({UTIL} / 100.0)) // site.getHeight() + 1) * site.getHeight()
m = d.micronToDBU(1)
fp.initFloorplan(odb.Rect(0, 0, side + 2 * m, side + 2 * m), odb.Rect(m, m, side + m, side + m), site)
techdb = d.getTech().getDB().getTech()
for line in open(P + "/openRoad/make_tracks.tcl"):
    w = line.split()
    if w[:1] == ["make_tracks"]:
        v = dict(zip(w[2::2], w[3::2]))
        fp.makeTracks(techdb.findLayer(w[1]), *(d.micronToDBU(float(v[k])) for k in ("-x_offset", "-x_pitch", "-y_offset", "-y_pitch")))
d.evalTclString('set ::P {{{P}}}; set ::VT {VT}; set ::PERIOD {PERIOD}; set ::UTIL {UTIL}; set ::ROUTE {int(ROUTE)}; set ::OUT {{{out}}}')
# one command at a time, so the log shows which one stopped
buf = ""
for line in open({REPO!r} + "/synth/asap7_pnr.tcl").read().splitlines(True):
    buf += line
    if buf.strip() and not buf.strip().startswith("#") and buf.count("{{") == buf.count("}}") and not line.rstrip().endswith(chr(92)):
        print("CMD", buf.strip().splitlines()[0][:100], flush=True)
        d.evalTclString("set ::cmd {{" + buf + "}}")
        d.evalTclString('set ::bad [catch {{uplevel #0 $::cmd}} e]; if {{$::bad}} {{puts "TCLERROR $e"; puts $::errorInfo}}; flush stdout')
        if d.evalTclString("set ::bad") != "0": raise SystemExit(1)
        buf = ""
    elif buf.strip().startswith("#") and chr(10) in buf and buf.count("{{") == buf.count("}}"): buf = ""
"""
log = f"{out}/openroad.log"
with open(log, "w") as f:
    rc = subprocess.run([PY, "-c", drv], stdout=f, stderr=subprocess.STDOUT).returncode
text = open(log, errors="replace").read()
stages = re.findall(r"STAGE (\S+)\s+wns\s+(-?[\d.]+) tns\s+(-?[\d.]+) hold\s+(-?[\d.]+)\s+cells (\d+)\s+t (\d+)", text)
for s in stages: print(f"{block}: {s[0]:14} slack {float(s[1]):8.0f} ps  hold {float(s[3]):6.0f} ps  {int(s[4]):7d} cells  {int(s[5]):5d} s", flush=True)
if not stages or "TCLERROR" in text or (rc and not os.path.exists(f"{out}/worst_reg_path.rpt")): sys.exit(f"{block}: OpenROAD stopped, see {log}\n" + text[-1500:])
last = stages[-1]
res = {}
area = re.search(r"Design area (\d+) u\^2 (\d+)% utilization", text)
wl = re.findall(r"Total wire ?length(?: =|:) (\d+) um", text)
reg = re.findall(r"(-?[\d.]+)\s+slack", open(f"{out}/worst_reg_path.rpt").read())
skew = re.findall(r"^\s*(-?[\d.]+) setup skew", open(f"{out}/skew.rpt").read(), flags=re.M)
power = re.search(r"^Total\s+\S+\s+\S+\s+\S+\s+(\S+)", open(f"{out}/power.rpt").read(), flags=re.M)
drc = None
if ROUTE and os.path.exists(f"{out}/drc.rpt"): drc = open(f"{out}/drc.rpt").read().count("violation type")
res.update(block=block, target_ps=PERIOD, stage=last[0], slack_ps=float(last[1]), corner=CORNER, vt=VT, min_period_ps=PERIOD - float(last[1]), reg_to_reg_ps=PERIOD - float(reg[0]) if reg else None, hold_slack_ps=float(last[3]),
           cells=int(last[4]), seconds=int(last[5]), cell_area_um2=int(area.group(1)) if area else None, utilization=int(area.group(2)) if area else None,
           wire_um=int(wl[-1]) if wl else None, skew_ps=float(skew[-1]) if skew else None, power_w=float(power.group(1)) if power else None,
           detailed_routed=ROUTE, drc=drc, stages=[[s[0], float(s[1]), int(s[4])] for s in stages])
json.dump(res, open(f"{out}/result.json", "w"), indent=1)
print(f"{block}: shortest clock period with wires {res['min_period_ps']:.0f} ps, ports given a fifth of the period on each side "
      f"(register to register {res['reg_to_reg_ps']:.0f}); wanted {PERIOD:.0f}")
