// CHECK-LABEL: op2map.catalog "single_tu"
// CHECK: op2map.loop @argmin_loop_loop_1
// CHECK-SAME: mode = argmin
// CHECK-SAME: classification = #op2map.cls<op2_near_miss>
// CHECK-SAME: code = "E_ARGMIN_ARGMAX_REDUCTION"
// CHECK: op2map.loop @whole_array_fill_arrayop_1
// CHECK-SAME: target = "fcflux", kind = "dat", mode = write
// CHECK-SAME: loop_kind = "whole_array"
module {
  func.func @argmin_loop(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                         %arg1: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "dt_arr"},
                         %arg2: !fir.ref<f64> {fir.bindc_name = "best"},
                         %arg3: !fir.ref<i32> {fir.bindc_name = "best_id"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFamEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %dt:2 = hlfir.declare %arg1(%sn) dummy_scope %0 arg 2 {uniq_name = "_QFamEdt_arr"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %best:2 = hlfir.declare %arg2 dummy_scope %0 arg 3 {uniq_name = "_QFamEbest"} : (!fir.ref<f64>, !fir.dscope) -> (!fir.ref<f64>, !fir.ref<f64>)
    %bid:2 = hlfir.declare %arg3 dummy_scope %0 arg 4 {uniq_name = "_QFamEbest_id"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %iel_a = fir.alloca i32
    %iel:2 = hlfir.declare %iel_a {uniq_name = "_QFamEiel"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %iel#0 : !fir.ref<i32>
      %i = fir.load %iel#0 : !fir.ref<i32>
      %i64 = fir.convert %i : (i32) -> i64
      %dd = hlfir.designate %dt#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %dv = fir.load %dd : !fir.ref<f64>
      %bv = fir.load %best#0 : !fir.ref<f64>
      %cmp = arith.cmpf olt, %dv, %bv : f64
      fir.if %cmp {
        hlfir.assign %dv to %best#0 : f64, !fir.ref<f64>
        %i2 = fir.load %iel#0 : !fir.ref<i32>
        hlfir.assign %i2 to %bid#0 : i32, !fir.ref<i32>
      }
      %next = arith.addi %i, %c1_i32 : i32
      fir.result %next : i32
    }
    return
  }

  func.func @whole_array_fill(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                              %arg1: !fir.ref<!fir.array<4x?xf64>> {fir.bindc_name = "fcflux"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFwaEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %c4 = arith.constant 4 : index
    %s2 = fir.shape %c4, %nidx : (index, index) -> !fir.shape<2>
    %fc:2 = hlfir.declare %arg1(%s2) dummy_scope %0 arg 2 {uniq_name = "_QFwaEfcflux"} : (!fir.ref<!fir.array<4x?xf64>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xf64>>, !fir.ref<!fir.array<4x?xf64>>)
    %cst = arith.constant 0.0 : f64
    hlfir.assign %cst to %fc#0 : f64, !fir.box<!fir.array<4x?xf64>>
    return
  }
}
