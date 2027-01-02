# The whole GPU on ASAP7: everything but the macros, which synth/asap7_top.py has already placed.
proc stage {name} {
  puts [format "STAGE %-14s wns %9.1f tns %11.1f hold %8.1f  cells %d  t %d s" $name \
    [sta::worst_slack -max] [sta::total_negative_slack -max] [sta::worst_slack -min] \
    [llength [[ord::get_db_block] getInsts]] [expr {[clock seconds] - $::T0}]]
}
proc reports {} {
  report_checks -path_delay max -format full_clock_expanded -fields {slew cap fanout} -digits 1 > $::OUT/worst_path.rpt
  report_checks -path_delay max -group_path_count 400 -unique_paths_to_endpoint -format end -digits 0 > $::OUT/endpoints.rpt
  report_checks -path_delay max -through [get_pins u_l1/rdata*] -digits 1 > $::OUT/from_memory.rpt
  report_checks -path_delay max -to [get_pins u_l1/*addr*] -digits 1 > $::OUT/to_memory.rpt
  report_clock_skew > $::OUT/skew.rpt
}
set ::T0 [clock seconds]
set_thread_count 2
suppress_message STA 1212
set clk [get_ports clk]
create_clock -name clk -period $::PERIOD $clk
set ins [lsearch -inline -all -not -exact [all_inputs] $clk]
# Ports are timed against the clock as it arrives at the memory, not as it enters the die: whatever is outside
# sits on the same clock tree. Without this the tree's own delay (0.85 ns) is charged to every output.
set_input_delay  [expr {$::PERIOD * 0.2}] -clock clk -reference_pin [get_pins u_l1/clk] $ins
set_output_delay [expr {$::PERIOD * 0.2}] -clock clk -reference_pin [get_pins u_l1/clk] [all_outputs]
set_driving_cell -lib_cell BUFx2_ASAP7_75t_$::VT -pin Y $ins
set_load 1.0 [all_outputs]
set_dont_use {*x1p*_ASAP7* *xp*_ASAP7* SDF* ICG*}
source $::P/setRC.tcl

cut_rows -halo_width_x 2 -halo_width_y 2
tapcell -distance 25 -tapcell_master TAPCELL_ASAP7_75t_$::VT -endcap_master TAPCELL_ASAP7_75t_$::VT
source $::P/openRoad/pdn/global_connect.tcl
global_connect
# The platform's grid does not build around these macros (the stand-in memory has no supply pins). The top
# level is placed and routed without one, so its routing is a little easier than it would really be.
source $::P/openRoad/pdn/grid_strategy-M1-M2-M5-M6.tcl
if {[catch {pdngen} e]} { puts "NOPDN $e" }
remove_buffers
# The blocks use M2 to M7 inside. The top level also has M8 and M9, which cross over them.
set_routing_layers -signal M2-M9 -clock M4-M9
set_global_routing_layer_adjustment M2-M9 0.25
place_pins -hor_layers M4 -ver_layers M5

# Plain placement: on a die this size, routability-driven placement kept undoing itself for half an hour
global_placement -density 0.55 -pad_left 1 -pad_right 1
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
reports
repair_timing -setup -hold -hold_margin 0.01
detailed_placement
check_placement
estimate_parasitics -placement
stage timing_repair
reports
write_db $::OUT/placed.odb

# Global routing of the whole die needs more than 15 GB; it runs only when asked for (--groute). Without it the
# wires are estimated from the placement, as they are before routing in any flow.
if {$::GROUTE} {
  # no pin_access step here: at this size it alone takes 8.5 GB
  global_route -congestion_iterations 30 -congestion_report_file $::OUT/congestion.rpt
  estimate_parasitics -global_routing
  stage global_route
  reports
  write_db $::OUT/global_route.odb
  repair_timing -setup -hold -hold_margin 0.01
  detailed_placement
  global_route -congestion_iterations 30 -congestion_report_file $::OUT/congestion.rpt
  estimate_parasitics -global_routing
  stage global_route2
  reports
}
report_design_area
write_db $::OUT/final.odb
write_def $::OUT/final.def
