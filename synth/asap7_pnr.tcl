# Place and route one block on ASAP7 with OpenROAD. Driven by synth/asap7_pnr.py, which reads the
# library and the netlist, makes the floorplan, and sets:
#   ::P platform folder   ::VT R, L or SL   ::PERIOD ps   ::UTIL percent   ::ROUTE 0/1   ::OUT folder
proc stage {name} {
  # worst setup slack, total negative slack, worst hold slack, and how long it took so far
  puts [format "STAGE %-14s wns %9.1f tns %11.1f hold %8.1f  cells %d  t %d s" $name \
    [sta::worst_slack -max] [sta::total_negative_slack -max] \
    [sta::worst_slack -min] [llength [[ord::get_db_block] getInsts]] [expr {[clock seconds] - $::T0}]]
}
proc reports {} {
  report_checks -path_delay max -format full_clock_expanded -fields {slew cap fanout} -digits 1 > $::OUT/worst_path.rpt
  report_checks -path_delay max -from [all_registers] -to [all_registers] -digits 1 > $::OUT/worst_reg_path.rpt
  report_checks -path_delay max -group_path_count 300 -unique_paths_to_endpoint -format end -digits 0 > $::OUT/endpoints.rpt
  report_clock_skew > $::OUT/skew.rpt
  report_power > $::OUT/power.rpt
}
set ::T0 [clock seconds]
set_thread_count 2
suppress_message STA 1212   ;# ASAP7's adders have output-to-output arcs on purpose
# One clock. Every other port gets a fifth of the period outside the block, on each side.
set clk [get_ports clk]
create_clock -name clk -period $::PERIOD $clk
set ins [lsearch -inline -all -not -exact [all_inputs] $clk]
set_input_delay  [expr {$::PERIOD * 0.2}] -clock clk $ins
set_output_delay [expr {$::PERIOD * 0.2}] -clock clk [all_outputs]
set_driving_cell -lib_cell BUFx2_ASAP7_75t_$::VT -pin Y $ins
set_load 1.0 [all_outputs]
set_dont_use {*x1p*_ASAP7* *xp*_ASAP7* SDF* ICG*}
source $::P/setRC.tcl

source $::P/openRoad/pdn/global_connect.tcl
global_connect
tapcell -distance 25 -tapcell_master TAPCELL_ASAP7_75t_$::VT -endcap_master TAPCELL_ASAP7_75t_$::VT
source $::P/openRoad/pdn/grid_strategy-M1-M2-M5-M6.tcl
pdngen
remove_buffers                            ;# placement decides where buffers go
set_routing_layers -signal M2-M7 -clock M4-M7
set_global_routing_layer_adjustment M2-M7 0.25
# memory pins on the top edge: in the whole GPU (asap7_top.py) that edge faces the memory
set_io_pin_constraint -pin_names {sram_*} -region top:*
place_pins -hor_layers M4 -ver_layers M5

# Timing-driven placement sizes every net twice along the way: hours for a block of 400,000 cells on two processors.
# Large blocks are placed for wire length and routability alone, and sized once afterwards.
set ::BIG [expr {[llength [[ord::get_db_block] getInsts]] > 100000}]
if {$::BIG} {
  global_placement -density [expr {$::UTIL / 100.0 + 0.15}] -routability_driven -pad_left 1 -pad_right 1
} else {
  global_placement -density [expr {$::UTIL / 100.0 + 0.15}] -timing_driven -routability_driven -pad_left 1 -pad_right 1
}
estimate_parasitics -placement
stage placed
repair_design
set_placement_padding -global -left 1 -right 1
detailed_placement
estimate_parasitics -placement
stage sized

repair_clock_inverters
clock_tree_synthesis -sink_clustering_enable -repair_clock_nets -buf_list [list BUFx4_ASAP7_75t_$::VT BUFx8_ASAP7_75t_$::VT BUFx12_ASAP7_75t_$::VT BUFx24_ASAP7_75t_$::VT]
set_propagated_clock [all_clocks]
detailed_placement
estimate_parasitics -placement
stage clock_tree
reports                                  ;# what is slow before any repair
repair_timing -setup -hold -hold_margin 0.01
detailed_placement
check_placement
estimate_parasitics -placement
stage timing_repair

pin_access
global_route -congestion_iterations 30 -congestion_report_file $::OUT/congestion.rpt
estimate_parasitics -global_routing
stage global_route
reports                                  ;# kept even if a later step runs out of time or memory
write_db $::OUT/global_route.odb
if {!$::BIG || [sta::worst_slack -max] < 0} {
  # the router's own wire lengths change the delays; repair once more against them
  repair_timing -setup -hold -hold_margin 0.01
  detailed_placement
  global_route -congestion_iterations 30 -congestion_report_file $::OUT/congestion.rpt
  estimate_parasitics -global_routing
  stage global_route2
}

if {$::ROUTE} {
  detailed_route -output_drc $::OUT/drc.rpt -droute_end_iter 20
  define_process_corner -ext_model_index 0 X
  extract_parasitics -ext_model_file $::P/rcx_patterns.rules
  write_spef $::OUT/final.spef
  read_spef $::OUT/final.spef
  stage routed
}

reports
report_design_area
write_db $::OUT/final.odb
# the block as a macro for the top level: its outline and pins, and its timing seen from outside
write_abstract_lef $::OUT/blk.lef
write_timing_model $::OUT/blk.lib
write_def $::OUT/final.def
