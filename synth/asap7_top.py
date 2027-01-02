#!/usr/bin/env python3
"""Place and route the whole GPU on ASAP7, with its large blocks as macros.

  python3 synth/asap7_top.py [--period PS] [--corner TT|SS] [--vt R|L|SL] [--groute] [--work DIR]

After synth/asap7_pnr.py has run, at the same corner and cells, for tile_rasterizer, bvh_rt_unit and
bwgf_shader_core: each left its outline and pins (blk.lef) and its timing seen from outside (blk.lib).
Here those three (the shader core eight times) and the 2 MB memory are placed as blocks, and everything
else in the GPU is placed and routed around them. Same tools and variables as asap7_pnr.py.

The memory is a stand-in: no 7 nm memory compiler is open. Its size is scaled from the platform's
FakeRAM macros (0.043 um2 a bit) and its timing is assumed: see SRAM_* below.
"""
import json, os, re, subprocess, sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
args = sys.argv[1:]
def opt(name, default):
    if name in args:
        i = args.index(name); v = args[i + 1]; del args[i:i + 2]; return v
    return default
WORK = os.path.abspath(opt("--work", os.path.join(REPO, "obj_dir", "asap7")))
PERIOD, CORNER, VT = float(opt("--period", "2773")), opt("--corner", "TT"), opt("--vt", "R")
GROUTE = "--groute" in args
if GROUTE: args.remove("--groute")
UTIL = float(opt("--util", "40"))            # how full the space left for standard cells may be
Y = os.environ.get("YOSYS", "yosys")
PY = os.environ.get("OPENROAD_PYTHON", sys.executable)
P = os.path.abspath(os.environ.get("ASAP7", os.path.join(WORK, "asap7")))
tag = "" if (CORNER, VT) == ("TT", "R") else f"_{CORNER}_{VT}"
out = os.path.join(WORK, "top" + tag)
os.makedirs(out, exist_ok=True)
os.chdir(WORK)
LIBS = " ".join("-liberty lib/" + f for f in sorted(os.listdir("lib")) if f.endswith(".lib"))
DONT = "-dont_use *x1p*_ASAP7* -dont_use *xp*_ASAP7* -dont_use SDF* -dont_use ICG*"

# the memory: 262,144 words of 64 bits, one clock to read
SRAM_BITS = 262144 * 64
SRAM_SIDE = round((SRAM_BITS * 0.043) ** 0.5)                      # um, square
SLOW = {"TT": 1.0, "SS": 1.7, "FF": 0.7}[CORNER]                   # the cells' own ratio between corners, measured
SRAM_CLK_TO_Q, SRAM_SETUP, SRAM_HOLD = 400 * SLOW, 50 * SLOW, 20   # ps: assumed, not from a memory compiler
BLOCKS = {"raster": "tile_rasterizer", "rt": "bvh_rt_unit", "shader_core": "bwgf_shader_core"}

def macro_files():
    """Each block's LEF and lib under its own name, and a LEF and lib for the memory."""
    sizes = {}
    for name, block in BLOCKS.items():
        d = f"pnr_{block}{tag}"
        if not os.path.exists(f"{d}/blk.lef"): sys.exit(f"run synth/asap7_pnr.py {block} --corner {CORNER} --vt {VT} first")
        lef = re.sub(r"\bblk\b", name, open(f"{d}/blk.lef").read())
        open(f"{out}/{name}.lef", "w").write(lef)
        open(f"{out}/{name}.lib", "w").write(re.sub(r'\(\s*"?blk"?\s*\)', f"({name})", open(f"{d}/blk.lib").read()))
        sizes[name] = tuple(float(v) for v in re.search(r"SIZE ([\d.]+) BY ([\d.]+)", lef).groups())
    pins = [("clk", "INPUT")] + [("we", "INPUT")] + [(f"waddr[{i}]", "INPUT") for i in range(18)] + [(f"wdata[{i}]", "INPUT") for i in range(64)] \
         + [(f"raddr[{i}]", "INPUT") for i in range(18)] + [(f"rdata[{i}]", "OUTPUT") for i in range(64)]
    S = SRAM_SIDE
    L = ["VERSION 5.7 ;", 'BUSBITCHARS "[]" ;', "MACRO l1_sram", "  CLASS BLOCK ;", "  FOREIGN l1_sram 0 0 ;", "  SYMMETRY X Y ;", f"  SIZE {S:.3f} BY {S:.3f} ;"]
    x0 = round((S / 2 - len(pins)) / 0.048) * 0.048                # pins 2 um apart along the bottom edge, on M5 tracks
    for i, (p, d) in enumerate(pins):
        x = x0 + round(2 * i / 0.048) * 0.048
        L += [f"  PIN {p}", f"    DIRECTION {d} ;", f"    USE {'CLOCK' if p == 'clk' else 'SIGNAL'} ;", "    PORT", "      LAYER M5 ;",
              f"      RECT {x:.3f} 0.000 {x + 0.024:.3f} 0.200 ;", "    END", f"  END {p}"]
    L += ["  OBS"] + [f"    LAYER M{k} ;\n    RECT 0 0.3 {S:.3f} {S:.3f} ;" for k in range(1, 8)] + ["  END", "END l1_sram", "", "END LIBRARY"]
    open(f"{out}/l1_sram.lef", "w").write("\n".join(L) + "\n")
    def bus(n, w, body): return f"  bus({n}) {{ bus_type : b{w}; {body} }}\n"
    chk = (f'direction : input; capacitance : 1.0; timing() {{ related_pin : "clk"; timing_type : setup_rising; '
           f'rise_constraint(scalar) {{ values("{SRAM_SETUP:.0f}"); }} fall_constraint(scalar) {{ values("{SRAM_SETUP:.0f}"); }} }} '
           f'timing() {{ related_pin : "clk"; timing_type : hold_rising; rise_constraint(scalar) {{ values("{SRAM_HOLD}"); }} fall_constraint(scalar) {{ values("{SRAM_HOLD}"); }} }}')
    q = (f'direction : output; timing() {{ related_pin : "clk"; timing_type : rising_edge; cell_rise(scalar) {{ values("{SRAM_CLK_TO_Q:.0f}"); }} '
         f'cell_fall(scalar) {{ values("{SRAM_CLK_TO_Q:.0f}"); }} rise_transition(scalar) {{ values("30"); }} fall_transition(scalar) {{ values("30"); }} }}')
    open(f"{out}/l1_sram.lib", "w").write(
        'library (l1_sram) {\n  delay_model : table_lookup;\n  time_unit : "1ps";\n  capacitive_load_unit (1,ff);\n  voltage_unit : "1V";\n  current_unit : "1mA";\n'
        '  pulling_resistance_unit : "1kohm";\n  leakage_power_unit : "1nW";\n  input_threshold_pct_rise : 50;\n  input_threshold_pct_fall : 50;\n'
        '  output_threshold_pct_rise : 50;\n  output_threshold_pct_fall : 50;\n  slew_lower_threshold_pct_rise : 10;\n  slew_upper_threshold_pct_rise : 90;\n'
        '  slew_lower_threshold_pct_fall : 10;\n  slew_upper_threshold_pct_fall : 90;\n  nom_voltage : 0.7;\n'
        '  type (b18) { base_type : array; data_type : bit; bit_width : 18; bit_from : 17; bit_to : 0; }\n'
        '  type (b64) { base_type : array; data_type : bit; bit_width : 64; bit_from : 63; bit_to : 0; }\n'
        f' cell (l1_sram) {{\n  area : {S * S:.0f};\n  is_macro_cell : true;\n  pin(clk) {{ direction : input; clock : true; capacitance : 5.0; }}\n  pin(we) {{ {chk} }}\n'
        + bus("waddr", 18, chk) + bus("wdata", 64, chk) + bus("raddr", 18, chk) + bus("rdata", 64, q) + " }\n}\n")
    sizes["l1_sram"] = (S, S)
    return sizes

sizes = macro_files()
net = f"{out}/net.v"
if not os.path.exists(net) or os.path.getmtime(net) < os.path.getmtime("gpu.il"):
    names = " ".join(chr(92) + b + "*" for b in ("tile_rasterizer", "bvh_rt_unit", "bwgf_shader_core", "bwgf_l1_sram"))
    # the blocks keep their boundary and become empty boxes; all else is flattened
    r = subprocess.run([Y, "-q", "-l", f"{out}/map.log", "-p", f"""read_rtlil gpu.il; hierarchy -top {chr(92)}bwgfgpu_top
        setattr -mod -set keep_hierarchy 1 {names}; flatten; blackbox {names}; hierarchy -top {chr(92)}bwgfgpu_top; rename -top top
        opt_expr -mux_undef; wreduce; peepopt; opt -full; wreduce; opt
        memory_map; opt -fast; booth; alumacc; opt -fast; techmap -map +/choices/kogge-stone.v; techmap; opt -fast
        dfflegalize -cell $_DFF_P_ x -cell $_DFFSR_PNN_ x -cell $_DLATCH_P_ x
        opt -fast; dfflibmap {LIBS} {DONT}; opt_clean
        autoname t:*DFF*
        abc -D {PERIOD:.0f} {LIBS} {DONT} -script "+strash;&get,-n;&dch,-f;&nf;&put;topo;stime,-p"
        opt_clean; setundef -zero; hilomap -singleton -hicell TIEHIx1_ASAP7_75t_R H -locell TIELOx1_ASAP7_75t_R L
        opt_clean -purge; tee -o {out}/stat.txt stat {LIBS}
        write_verilog -noattr -noexpr -nohex -nodec {out}/net_raw.v"""], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if r.returncode: sys.exit(f"yosys failed, see {out}/map.log:\n{r.stderr[-1500:]}")
    v = open(f"{out}/net_raw.v").read()
    for base, name in (("tile_rasterizer", "raster"), ("bvh_rt_unit", "rt"), ("bwgf_l1_sram", "l1_sram"), ("bwgf_shader_core", "shader_core")):
        v = re.sub(r"\\" + base + r"\$\S+", name, v)                                   # the blocks under their macro names
    v = re.sub(r"(\(\* blackbox \*\)\s*)?module (raster|rt|l1_sram|shader_core)\(.*?endmodule\n", "", v, flags=re.S)   # the LEF macros stand for these
    if VT != "R": v = v.replace("_ASAP7_75t_R", "_ASAP7_75t_" + VT)
    open(net, "w").write(v)

drv = f"""
import math, openroad
from openroad import odb
P, OUT, VT = {P!r}, {out!r}, {VT!r}
tech = openroad.Tech()
tech.readLef(P + "/lef/asap7_tech_1x_201209.lef"); tech.readLef(P + "/lef/asap7sc7p5t_28_" + VT + "_1x_220121a.lef")
for f in ("AO_xVT_c_nldm_211120.lib.gz", "INVBUF_xVT_c_nldm_220122.lib.gz", "OA_xVT_c_nldm_211120.lib.gz",
          "SIMPLE_xVT_c_nldm_211120.lib.gz", "SEQ_xVT_c_nldm_220123.lib"):
    tech.readLiberty(P + "/lib/NLDM/asap7sc7p5t_" + f.replace("x", VT).replace("_c_", "_{CORNER}_"))
for m in ("raster", "rt", "shader_core", "l1_sram"):
    tech.readLef(OUT + "/" + m + ".lef"); tech.readLiberty(OUT + "/" + m + ".lib")
d = openroad.Design(tech)
d.evalTclString("suppress_message STA 1212")
d.readVerilog({net!r}); d.link("top")
blk = d.getBlock()
um = d.micronToDBU
S = {sizes!r}
# Floorplan: along the bottom the ray tracer, the shader cores (four columns of two) and the rasteriser, with
# channels between them; a band for the rest of the logic; the memory above, its pins facing the band. The
# shader cores sit in the middle, under the memory's pins: eight of them read it.
m, c = 10.0, 30.0
cells = sum(i.getMaster().getWidth() * i.getMaster().getHeight() for i in blk.getInsts() if not i.getMaster().isBlock()) / um(1) ** 2
sw, sh = S["shader_core"]
xs = m + S["rt"][0] + c; xr = xs + 4 * (sw + c)
Wb = xr + S["raster"][0]
Hb = max(S["rt"][1], S["raster"][1], 2 * sh + c)
W = max(Wb, S["l1_sram"][0]) + 2 * m
Hs = Hb - (2 * sh + c)                                    # the cores stand at the top of the bottom band
free = W * Hb - S["rt"][0] * S["rt"][1] - S["raster"][0] * S["raster"][1] - 8 * sw * sh      # channels and corners of the bottom band
G = max(100.0, (cells / ({UTIL} / 100.0) - 0.5 * free) / W)                                      # height of the logic band
H = m + Hb + G + S["l1_sram"][1] + m
site = d.getFloorplan().findSite("asap7sc7p5t")
snap = lambda v, g: int(um(v) // g * g)
d.getFloorplan().initFloorplan(odb.Rect(0, 0, snap(W, 432), snap(H, 270)), odb.Rect(um(1), um(1), snap(W, 432) - um(1), snap(H, 270) - um(1)), site)
techdb = d.getTech().getDB().getTech()
for line in open(P + "/openRoad/make_tracks.tcl"):
    w = line.split()
    if w[:1] == ["make_tracks"]:
        v = dict(zip(w[2::2], w[3::2]))
        d.getFloorplan().makeTracks(techdb.findLayer(w[1]), *(um(float(v[k])) for k in ("-x_offset", "-x_pitch", "-y_offset", "-y_pitch")))
cores = sorted(i.getName() for i in blk.getInsts() if i.getMaster().getName() == "shader_core")
where = {{"rt": (m, m), "raster": (xr, m), "l1_sram": ((W - S["l1_sram"][0]) / 2, m + Hb + G)}}
for i in blk.getInsts():
    n = i.getMaster().getName()
    if n in where: xy = where[n]
    elif n == "shader_core": k = cores.index(i.getName()); xy = (xs + (k % 4) * (sw + c), m + Hs + (k // 4) * (sh + c))
    else: continue
    i.setOrient("R0"); i.setLocation(snap(xy[0], 432), snap(xy[1], 270)); i.setPlacementStatus("FIRM")
    print("MACRO", n, i.getName(), xy, flush=True)
print("FLOORPLAN die %.0f x %.0f um, logic band %.0f um high, %.0f um2 of standard cells" % (W, H, G, cells), flush=True)
d.evalTclString('set ::P {{{P}}}; set ::VT {VT}; set ::PERIOD {PERIOD}; set ::GROUTE {int(GROUTE)}; set ::OUT {{{out}}}')
buf = ""
for line in open({REPO!r} + "/synth/asap7_top.tcl").read().splitlines(True):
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
for s in stages: print(f"top: {s[0]:14} slack {float(s[1]):8.0f} ps  hold {float(s[3]):6.0f} ps  {int(s[4]):7d} cells  {int(s[5]):5d} s", flush=True)
if not stages or "TCLERROR" in text or rc: sys.exit(f"top: OpenROAD stopped, see {log}\n" + text[-1500:])
last = stages[-1]
# Paths that end at a port depend on what is outside and on where the ports are put; they are reported apart.
ends = re.findall(r"^(\S+) \(\S+\)\s+-?\d+\s+-?\d+\s+(-?\d+)", open(f"{out}/endpoints.rpt").read(), flags=re.M)
inside = min(int(s) for n, s in ends if "/" in n or "$" in n)
ports = min([int(s) for n, s in ends if not ("/" in n or "$" in n)] or [0])
fp = re.search(r"FLOORPLAN die (\d+) x (\d+) um", text)
res = dict(corner=CORNER, vt=VT, target_ps=PERIOD, stage=last[0], slack_ps=float(last[1]), min_period_ps=PERIOD - inside, inside_slack_ps=inside, port_slack_ps=ports,  hold_slack_ps=float(last[3]),
           cells=int(last[4]), seconds=int(last[5]), die_um=[int(fp.group(1)), int(fp.group(2))], sram_side_um=SRAM_SIDE, sram_clk_to_q_ps=SRAM_CLK_TO_Q,
           stages=[[s[0], float(s[1]), int(s[4])] for s in stages])
json.dump(res, open(f"{out}/result.json", "w"), indent=1)
print(f"top: shortest clock period of the whole GPU {res['min_period_ps']:.0f} ps at {CORNER}, between its own registers, blocks and memory; "
      f"wanted {PERIOD:.0f}. Worst path to a port: slack {ports} ps with a fifth of the period outside.")
