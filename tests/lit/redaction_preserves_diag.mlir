// Verify that running --fua-anonymize followed by --fua-loop-analysis
// strips EVERY proprietary identifier yet still triggers E_DOUBLE_INDIRECTION!
// CHECK-NOT: classified_mesh_mod
// CHECK-NOT: secret_reactor_core_flux
// CHECK-NOT: secret_map_a
// CHECK-NOT: /confidential/
// CHECK: op2map.loop @fn_0001_loop_1
// CHECK-SAME: classification = #op2map.cls<non_op2>
// CHECK-SAME: code = "E_DOUBLE_INDIRECTION"
module {
  func.func @_QMclassified_mesh_modPsecret_reactor_core_flux(
      %arg0: !fir.ref<i32> {fir.bindc_name = "secret_ncells"},
      %arg1: !fir.ref<!fir.array<4x?xi32>> {fir.bindc_name = "secret_map_a"},
      %arg2: !fir.ref<!fir.array<4x?xi32>> {fir.bindc_name = "secret_map_b"},
      %arg3: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "secret_flux"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %n:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QMclassified_mesh_modFsecretEsecret_ncells"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>) loc("/confidential/reactor/solver.f90":10:1)
    %n32 = fir.load %n#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %c4 = arith.constant 4 : index
    %s4n = fir.shape %c4, %nidx : (index, index) -> !fir.shape<2>
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %ma:2 = hlfir.declare %arg1(%s4n) dummy_scope %0 arg 2 {uniq_name = "_QMclassified_mesh_modFsecretEsecret_map_a"} : (!fir.ref<!fir.array<4x?xi32>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xi32>>, !fir.ref<!fir.array<4x?xi32>>)
    %mb:2 = hlfir.declare %arg2(%s4n) dummy_scope %0 arg 3 {uniq_name = "_QMclassified_mesh_modFsecretEsecret_map_b"} : (!fir.ref<!fir.array<4x?xi32>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xi32>>, !fir.ref<!fir.array<4x?xi32>>)
    %fl:2 = hlfir.declare %arg3(%sn) dummy_scope %0 arg 4 {uniq_name = "_QMclassified_mesh_modFsecretEsecret_flux"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %iel_a = fir.alloca i32 {bindc_name = "secret_iv", uniq_name = "_QMclassified_mesh_modFsecretEsecret_iv"}
    %iel:2 = hlfir.declare %iel_a {uniq_name = "_QMclassified_mesh_modFsecretEsecret_iv"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %iel#0 : !fir.ref<i32>
      %i = fir.load %iel#0 : !fir.ref<i32>
      %i64 = fir.convert %i : (i32) -> i64
      %d1 = hlfir.designate %ma#0 (%c1, %i64) : (!fir.box<!fir.array<4x?xi32>>, index, i64) -> !fir.ref<i32>
      %v1 = fir.load %d1 : !fir.ref<i32>
      %v1_64 = fir.convert %v1 : (i32) -> i64
      %d2 = hlfir.designate %mb#0 (%c1, %v1_64) : (!fir.box<!fir.array<4x?xi32>>, index, i64) -> !fir.ref<i32>
      %v2 = fir.load %d2 : !fir.ref<i32>
      %v2_64 = fir.convert %v2 : (i32) -> i64
      %df = hlfir.designate %fl#0 (%v2_64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %fv = fir.load %df : !fir.ref<f64>
      hlfir.assign %fv to %df : f64, !fir.ref<f64>
      %next = arith.addi %i, %c1_i32 : i32
      fir.result %next : i32
    }
    return
  }
}
