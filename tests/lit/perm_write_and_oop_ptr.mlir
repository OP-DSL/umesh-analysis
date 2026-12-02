// CHECK-LABEL: op2map.catalog "single_tu"
// CHECK: op2map.loop @perm_write_kernel_loop_1
// CHECK-SAME: classification = #op2map.cls<op2_near_miss>
// CHECK-SAME: E_PERMUTATION_INDIRECT_WRITE
// CHECK-NOT: E_INDIRECT_WRITE_CONFLICT
// CHECK: op2map.loop @ptr_alias_range_loop_loop_1
// CHECK-SAME: #op2map.access<target = "phi", kind = "dat", mode = inc, depth = 1, maps = ["grid%faces_c"], cols = [0, 1], comp = "static", callees = []>
// CHECK-SAME: classification = #op2map.cls<op2_conformant>
module {
  // 1. Depth-1 indirect write solely through a permutation map (ielsort) -> op2_near_miss!
  func.func @perm_write_kernel(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                               %arg1: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "ielsort"},
                               %arg2: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "src"},
                               %arg3: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "dst"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFpwEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %perm:2 = hlfir.declare %arg1(%sn) dummy_scope %0 arg 2 {uniq_name = "_QFpwEielsort"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %src:2 = hlfir.declare %arg2(%sn) dummy_scope %0 arg 3 {uniq_name = "_QFpwEsrc"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %dst:2 = hlfir.declare %arg3(%sn) dummy_scope %0 arg 4 {uniq_name = "_QFpwEdst"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %ii_a = fir.alloca i32
    %ii:2 = hlfir.declare %ii_a {uniq_name = "_QFpwEii"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %ii#0 : !fir.ref<i32>
      %il = fir.load %ii#0 : !fir.ref<i32>
      %i64 = fir.convert %il : (i32) -> i64
      %pd = hlfir.designate %perm#0 (%i64) : (!fir.box<!fir.array<?xi32>>, i64) -> !fir.ref<i32>
      %iel = fir.load %pd : !fir.ref<i32>
      %iel64 = fir.convert %iel : (i32) -> i64
      %sd = hlfir.designate %src#0 (%iel64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %sv = fir.load %sd : !fir.ref<f64>
      %dd = hlfir.designate %dst#0 (%iel64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      hlfir.assign %sv to %dd : f64, !fir.ref<f64>
      %in = arith.addi %il, %c1_i32 : i32
      fir.result %in : i32
    }
    return
  }

  // 2. Local Fortran pointer alias `faces_c => grid%faces_c` + range-array loop bounds!
  func.func @ptr_alias_range_loop(
      %arg0: !fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>> {fir.bindc_name = "grid"},
      %arg1: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "phi"},
      %arg2: !fir.ref<i32> {fir.bindc_name = "n_cells"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %grid:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFprEgrid"} : (!fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>>, !fir.dscope) -> (!fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>>, !fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>>)
    %nc:2 = hlfir.declare %arg2 dummy_scope %0 arg 3 {uniq_name = "_QFprEn_cells"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %nc32 = fir.load %nc#0 : !fir.ref<i32>
    %ncIdx = fir.convert %nc32 : (i32) -> index
    %snc = fir.shape %ncIdx : (index) -> !fir.shape<1>
    %phi:2 = hlfir.declare %arg1(%snc) dummy_scope %0 arg 2 {uniq_name = "_QFprEphi"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)

    // Local pointer: faces_c => grid%faces_c
    %fc_slot = fir.alloca !fir.box<!fir.ptr<!fir.array<?x?xi32>>>
    %fc_ptr:2 = hlfir.declare %fc_slot {fortran_attrs = #fir.var_attrs<pointer>, uniq_name = "_QFprEfaces_c"} : (!fir.ref<!fir.box<!fir.ptr<!fir.array<?x?xi32>>>>) -> (!fir.ref<!fir.box<!fir.ptr<!fir.array<?x?xi32>>>>, !fir.ref<!fir.box<!fir.ptr<!fir.array<?x?xi32>>>>)
    %g_fc = hlfir.designate %grid#0{"faces_c"} : (!fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>>) -> !fir.ref<!fir.box<!fir.heap<!fir.array<?x?xi32>>>>
    %g_fc_box = fir.load %g_fc : !fir.ref<!fir.box<!fir.heap<!fir.array<?x?xi32>>>>
    %reboxed = fir.rebox %g_fc_box : (!fir.box<!fir.heap<!fir.array<?x?xi32>>>) -> !fir.box<!fir.ptr<!fir.array<?x?xi32>>>
    fir.store %reboxed to %fc_ptr#0 : !fir.ref<!fir.box<!fir.ptr<!fir.array<?x?xi32>>>>

    // Range bounds: grid%f_face(grid%n_regions) .. grid%l_face(grid%n_regions)
    %nr_ref = hlfir.designate %grid#0{"n_regions"} : (!fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>>) -> !fir.ref<i32>
    %nr = fir.load %nr_ref : !fir.ref<i32>
    %nr64 = fir.convert %nr : (i32) -> i64
    %ff_arr_ref = hlfir.designate %grid#0{"f_face"} : (!fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>>) -> !fir.ref<!fir.box<!fir.heap<!fir.array<?xi32>>>>
    %ff_box = fir.load %ff_arr_ref : !fir.ref<!fir.box<!fir.heap<!fir.array<?xi32>>>>
    %ff_el = hlfir.designate %ff_box (%nr64) : (!fir.box<!fir.heap<!fir.array<?xi32>>>, i64) -> !fir.ref<i32>
    %lb32 = fir.load %ff_el : !fir.ref<i32>
    %lb = fir.convert %lb32 : (i32) -> index
    %lf_arr_ref = hlfir.designate %grid#0{"l_face"} : (!fir.ref<!fir.type<_QMgridTgrid_t{n_regions:i32,f_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,l_face:!fir.box<!fir.heap<!fir.array<?xi32>>>,faces_c:!fir.box<!fir.heap<!fir.array<?x?xi32>>>}>>) -> !fir.ref<!fir.box<!fir.heap<!fir.array<?xi32>>>>
    %lf_box = fir.load %lf_arr_ref : !fir.ref<!fir.box<!fir.heap<!fir.array<?xi32>>>>
    %lf_el = hlfir.designate %lf_box (%nr64) : (!fir.box<!fir.heap<!fir.array<?xi32>>>, i64) -> !fir.ref<i32>
    %ub32 = fir.load %lf_el : !fir.ref<i32>
    %ub = fir.convert %ub32 : (i32) -> index

    %s_a = fir.alloca i32
    %s:2 = hlfir.declare %s_a {uniq_name = "_QFprEs"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i64 = arith.constant 1 : i64
    %c2_i64 = arith.constant 2 : i64
    %c1_i32 = arith.constant 1 : i32
    %one_f = arith.constant 1.0 : f64
    %r = fir.do_loop %iv = %lb to %ub step %c1 iter_args(%acc = %lb32) -> (i32) {
      fir.store %acc to %s#0 : !fir.ref<i32>
      %sl = fir.load %s#0 : !fir.ref<i32>
      %s64 = fir.convert %sl : (i32) -> i64
      %fc_b = fir.load %fc_ptr#0 : !fir.ref<!fir.box<!fir.ptr<!fir.array<?x?xi32>>>>
      %c1d = hlfir.designate %fc_b (%c1_i64, %s64) : (!fir.box<!fir.ptr<!fir.array<?x?xi32>>>, i64, i64) -> !fir.ref<i32>
      %c1v = fir.load %c1d : !fir.ref<i32>
      %c1_64 = fir.convert %c1v : (i32) -> i64
      %c2d = hlfir.designate %fc_b (%c2_i64, %s64) : (!fir.box<!fir.ptr<!fir.array<?x?xi32>>>, i64, i64) -> !fir.ref<i32>
      %c2v = fir.load %c2d : !fir.ref<i32>
      %c2_64 = fir.convert %c2v : (i32) -> i64
      %p1d = hlfir.designate %phi#0 (%c1_64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %p1v = fir.load %p1d : !fir.ref<f64>
      %p1n = arith.subf %p1v, %one_f : f64
      hlfir.assign %p1n to %p1d : f64, !fir.ref<f64>
      %p2d = hlfir.designate %phi#0 (%c2_64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %p2v = fir.load %p2d : !fir.ref<f64>
      %p2n = arith.addf %p2v, %one_f : f64
      hlfir.assign %p2n to %p2d : f64, !fir.ref<f64>
      %sn_next = arith.addi %sl, %c1_i32 : i32
      fir.result %sn_next : i32
    }
    return
  }
}
