// CHECK-LABEL: op2map.catalog "bookleaf_demo"
// CHECK: op2map.set @set_cells
// CHECK: op2map.set @set_nodes
// CHECK: op2map.map @map_ielnd
// CHECK: op2map.dat @dat_elpressure
// CHECK: op2map.loop @loop_force_p
// CHECK: op2map.off_loop_access
module {
  op2map.catalog "bookleaf_demo" {
    op2map.set @set_cells {
      confidence = "high",
      extent_expr = "sizes%nel2",
      inferred_from = "alloc+loop",
      is_dynamic = false
    }
    op2map.set @set_nodes {
      confidence = "high",
      extent_expr = "sizes%nnd2",
      inferred_from = "alloc+indirection",
      is_dynamic = false
    }
    op2map.map @map_ielnd {
      arity = 4 : i64,
      from_set = @set_cells,
      index_base = 1 : i32,
      kind = #op2map.map_kind<fixed_arity>,
      layout = "arity_major",
      storage = "ielnd",
      to_set = @set_nodes
    }
    op2map.dat @dat_elpressure {
      alias_group = "ag_1",
      element_type = f64,
      per_entity_shape = array<i64: 1>,
      scratch_conflict = false,
      set = @set_cells,
      storage_kind = "pointer_handle"
    }
    op2map.loop @loop_force_p {
      accesses = [
        #op2map.access<target = "@dat_elpressure", kind = "dat", mode = read, depth = 0, maps = [], cols = [], comp = "static", callees = []>
      ],
      bound_expr = "1..sizes%nel",
      call_context = "ctx_001",
      classification = #op2map.cls<op2_conformant>,
      enclosing_func = "_QMhydro_kn_getforce_modPhydro_kn_getforcep",
      issues = [],
      iteration_set = @set_cells,
      loop_kind = "do_loop",
      source_loc = "hydro_kn_getforce.f90:41"
    }
    op2map.off_loop_access {
      detail = "TYPH_Start_Exch(HALFSTEP)",
      enclosing_func = "_QMhydro_dr_initacceleration_modPhydro_dr_initacceleration",
      kind = "halo_exchange",
      mode = #op2map.mode<rw>,
      source_loc = "hydro_dr_initacceleration.f90:74",
      target = @dat_elpressure
    }
  }
}
