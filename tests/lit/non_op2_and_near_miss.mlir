// CHECK-LABEL: op2map.catalog "single_tu"
// CHECK: op2map.loop @double_indirect_genuine_loop_1
// CHECK-SAME: classification = #op2map.cls<non_op2>
// CHECK-SAME: code = "E_DOUBLE_INDIRECTION"
// CHECK: op2map.loop @double_indirect_perm_loop_1
// CHECK-SAME: classification = #op2map.cls<op2_near_miss>
// CHECK-SAME: code = "E_DOUBLE_INDIRECTION_PERMUTATION"
// CHECK: op2map.loop @csr_variable_arity_loop_1
// CHECK-SAME: classification = #op2map.cls<non_op2>
// CHECK-SAME: code = "E_VARIABLE_ARITY_CSR"
module {
  func.func @double_indirect_genuine(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                                     %arg1: !fir.ref<!fir.array<4x?xi32>> {fir.bindc_name = "ielel"},
                                     %arg2: !fir.ref<!fir.array<4x?xi32>> {fir.bindc_name = "ielnd"},
                                     %arg3: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "ndval"},
                                     %arg4: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "out"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFdblEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %c4 = arith.constant 4 : index
    %s4n = fir.shape %c4, %nidx : (index, index) -> !fir.shape<2>
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %ielel:2 = hlfir.declare %arg1(%s4n) dummy_scope %0 arg 2 {uniq_name = "_QFdblEielel"} : (!fir.ref<!fir.array<4x?xi32>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xi32>>, !fir.ref<!fir.array<4x?xi32>>)
    %ielnd:2 = hlfir.declare %arg2(%s4n) dummy_scope %0 arg 3 {uniq_name = "_QFdblEielnd"} : (!fir.ref<!fir.array<4x?xi32>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xi32>>, !fir.ref<!fir.array<4x?xi32>>)
    %ndval:2 = hlfir.declare %arg3(%sn) dummy_scope %0 arg 4 {uniq_name = "_QFdblEndval"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %out:2 = hlfir.declare %arg4(%sn) dummy_scope %0 arg 5 {uniq_name = "_QFdblEout"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %iel_a = fir.alloca i32
    %iel:2 = hlfir.declare %iel_a {uniq_name = "_QFdblEiel"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %iel#0 : !fir.ref<i32>
      %i = fir.load %iel#0 : !fir.ref<i32>
      %i64 = fir.convert %i : (i32) -> i64
      %n1d = hlfir.designate %ielel#0 (%c1, %i64) : (!fir.box<!fir.array<4x?xi32>>, index, i64) -> !fir.ref<i32>
      %n1 = fir.load %n1d : !fir.ref<i32>
      %n1_64 = fir.convert %n1 : (i32) -> i64
      %n2d = hlfir.designate %ielnd#0 (%c1, %n1_64) : (!fir.box<!fir.array<4x?xi32>>, index, i64) -> !fir.ref<i32>
      %n2 = fir.load %n2d : !fir.ref<i32>
      %n2_64 = fir.convert %n2 : (i32) -> i64
      %vd = hlfir.designate %ndval#0 (%n2_64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %v = fir.load %vd : !fir.ref<f64>
      %od = hlfir.designate %out#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      hlfir.assign %v to %od : f64, !fir.ref<f64>
      %next = arith.addi %i, %c1_i32 : i32
      fir.result %next : i32
    }
    return
  }

  func.func @double_indirect_perm(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                                  %arg1: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "ielsort"},
                                  %arg2: !fir.ref<!fir.array<4x?xi32>> {fir.bindc_name = "ielnd"},
                                  %arg3: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "ndmass"},
                                  %arg4: !fir.ref<!fir.array<4x?xf64>> {fir.bindc_name = "cnmass"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFpermEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %c4 = arith.constant 4 : index
    %s4n = fir.shape %c4, %nidx : (index, index) -> !fir.shape<2>
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %ielsort:2 = hlfir.declare %arg1(%sn) dummy_scope %0 arg 2 {uniq_name = "_QFpermEielsort"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %ielnd:2 = hlfir.declare %arg2(%s4n) dummy_scope %0 arg 3 {uniq_name = "_QFpermEielnd"} : (!fir.ref<!fir.array<4x?xi32>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xi32>>, !fir.ref<!fir.array<4x?xi32>>)
    %ndmass:2 = hlfir.declare %arg3(%sn) dummy_scope %0 arg 4 {uniq_name = "_QFpermEndmass"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %cnmass:2 = hlfir.declare %arg4(%s4n) dummy_scope %0 arg 5 {uniq_name = "_QFpermEcnmass"} : (!fir.ref<!fir.array<4x?xf64>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xf64>>, !fir.ref<!fir.array<4x?xf64>>)
    %kk_a = fir.alloca i32
    %kk:2 = hlfir.declare %kk_a {uniq_name = "_QFpermEkk"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %iel_a = fir.alloca i32
    %iel:2 = hlfir.declare %iel_a {uniq_name = "_QFpermEiel"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %ind_a = fir.alloca i32
    %ind:2 = hlfir.declare %ind_a {uniq_name = "_QFpermEind"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %kk#0 : !fir.ref<i32>
      %k = fir.load %kk#0 : !fir.ref<i32>
      %k64 = fir.convert %k : (i32) -> i64
      %sd = hlfir.designate %ielsort#0 (%k64) : (!fir.box<!fir.array<?xi32>>, i64) -> !fir.ref<i32>
      %sv = fir.load %sd : !fir.ref<i32>
      hlfir.assign %sv to %iel#0 : i32, !fir.ref<i32>
      %il = fir.load %iel#0 : !fir.ref<i32>
      %i64 = fir.convert %il : (i32) -> i64
      %nd_m = hlfir.designate %ielnd#0 (%c1, %i64) : (!fir.box<!fir.array<4x?xi32>>, index, i64) -> !fir.ref<i32>
      %nv = fir.load %nd_m : !fir.ref<i32>
      hlfir.assign %nv to %ind#0 : i32, !fir.ref<i32>
      %cm = hlfir.designate %cnmass#0 (%c1, %i64) : (!fir.box<!fir.array<4x?xf64>>, index, i64) -> !fir.ref<f64>
      %cmv = fir.load %cm : !fir.ref<f64>
      %indv = fir.load %ind#0 : !fir.ref<i32>
      %ind64 = fir.convert %indv : (i32) -> i64
      %nm = hlfir.designate %ndmass#0 (%ind64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %old = fir.load %nm : !fir.ref<f64>
      %sum = arith.addf %old, %cmv : f64
      hlfir.assign %sum to %nm : f64, !fir.ref<f64>
      %next = arith.addi %k, %c1_i32 : i32
      fir.result %next : i32
    }
    return
  }

  func.func @csr_variable_arity(%arg0: !fir.ref<i32> {fir.bindc_name = "nmx"},
                                %arg1: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "imxfcp"},
                                %arg2: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "imxncp"},
                                %arg3: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "mxarray"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nmx:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFcsrEnmx"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nmx#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %imxfcp:2 = hlfir.declare %arg1(%sn) dummy_scope %0 arg 2 {uniq_name = "_QFcsrEimxfcp"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %imxncp:2 = hlfir.declare %arg2(%sn) dummy_scope %0 arg 3 {uniq_name = "_QFcsrEimxncp"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %mxarray:2 = hlfir.declare %arg3(%sn) dummy_scope %0 arg 4 {uniq_name = "_QFcsrEmxarray"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %imx_a = fir.alloca i32
    %imx:2 = hlfir.declare %imx_a {uniq_name = "_QFcsrEimx"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %icp_a = fir.alloca i32
    %icp:2 = hlfir.declare %icp_a {uniq_name = "_QFcsrEicp"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %ii_a = fir.alloca i32
    %ii:2 = hlfir.declare %ii_a {uniq_name = "_QFcsrEii"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %cst = arith.constant 0.0 : f64
    %r0 = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %imx#0 : !fir.ref<i32>
      %imxv = fir.load %imx#0 : !fir.ref<i32>
      %imx64 = fir.convert %imxv : (i32) -> i64
      %fd = hlfir.designate %imxfcp#0 (%imx64) : (!fir.box<!fir.array<?xi32>>, i64) -> !fir.ref<i32>
      %fv = fir.load %fd : !fir.ref<i32>
      hlfir.assign %fv to %icp#0 : i32, !fir.ref<i32>
      %cd = hlfir.designate %imxncp#0 (%imx64) : (!fir.box<!fir.array<?xi32>>, i64) -> !fir.ref<i32>
      %cnt = fir.load %cd : !fir.ref<i32>
      %cntIdx = fir.convert %cnt : (i32) -> index
      %r1 = fir.do_loop %jv = %c1 to %cntIdx step %c1 iter_args(%jacc = %c1_i32) -> (i32) {
        fir.store %jacc to %ii#0 : !fir.ref<i32>
        %cpv = fir.load %icp#0 : !fir.ref<i32>
        %cp64 = fir.convert %cpv : (i32) -> i64
        %md = hlfir.designate %mxarray#0 (%cp64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
        hlfir.assign %cst to %md : f64, !fir.ref<f64>
        %cpn = arith.addi %cpv, %c1_i32 : i32
        hlfir.assign %cpn to %icp#0 : i32, !fir.ref<i32>
        %jn = arith.addi %jacc, %c1_i32 : i32
        fir.result %jn : i32
      }
      %next = arith.addi %imxv, %c1_i32 : i32
      fir.result %next : i32
    }
    return
  }
}
