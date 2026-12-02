// CHECK-LABEL: op2map.catalog "single_tu"
// CHECK: op2map.loop @direct_rw_loop_1
// CHECK-SAME: #op2map.access<target = "p", kind = "dat", mode = read, depth = 0, maps = [], cols = [], comp = "static", callees = []>
// CHECK-SAME: #op2map.access<target = "f", kind = "dat", mode = write, depth = 0, maps = [], cols = [], comp = "static", callees = []>
// CHECK-SAME: classification = #op2map.cls<op2_conformant>
// CHECK: op2map.loop @indirect_inc_loop_1
// CHECK-SAME: #op2map.access<target = "cnfx", kind = "dat", mode = read, depth = 0, maps = [], cols = [], comp = "static", callees = []>
// CHECK-SAME: #op2map.access<target = "ndf", kind = "dat", mode = inc, depth = 1, maps = ["ielnd"], cols = [0, 1, 2, 3], comp = "static", callees = []>
// CHECK-SAME: classification = #op2map.cls<op2_conformant>
module {
  func.func @direct_rw(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                       %arg1: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "p"},
                       %arg2: !fir.ref<!fir.array<4x?xf64>> {fir.bindc_name = "f"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFdirectEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %s1 = fir.shape %nidx : (index) -> !fir.shape<1>
    %p:2 = hlfir.declare %arg1(%s1) dummy_scope %0 arg 2 {uniq_name = "_QFdirectEp"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %c4 = arith.constant 4 : index
    %s2 = fir.shape %c4, %nidx : (index, index) -> !fir.shape<2>
    %f:2 = hlfir.declare %arg2(%s2) dummy_scope %0 arg 3 {uniq_name = "_QFdirectEf"} : (!fir.ref<!fir.array<4x?xf64>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xf64>>, !fir.ref<!fir.array<4x?xf64>>)
    %iel_a = fir.alloca i32
    %iel:2 = hlfir.declare %iel_a {uniq_name = "_QFdirectEiel"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %res = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %iel#0 : !fir.ref<i32>
      %i = fir.load %iel#0 : !fir.ref<i32>
      %i64 = fir.convert %i : (i32) -> i64
      %pd = hlfir.designate %p#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %pv = fir.load %pd : !fir.ref<f64>
      %fd = hlfir.designate %f#0 (%c1, %i64) : (!fir.box<!fir.array<4x?xf64>>, index, i64) -> !fir.ref<f64>
      hlfir.assign %pv to %fd : f64, !fir.ref<f64>
      %next = arith.addi %i, %c1_i32 : i32
      fir.result %next : i32
    }
    return
  }

  func.func @indirect_inc(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                          %arg1: !fir.ref<i32> {fir.bindc_name = "nnd"},
                          %arg2: !fir.ref<!fir.array<4x?xi32>> {fir.bindc_name = "ielnd"},
                          %arg3: !fir.ref<!fir.array<4x?xf64>> {fir.bindc_name = "cnfx"},
                          %arg4: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "ndf"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFindEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %nnd:2 = hlfir.declare %arg1 dummy_scope %0 arg 2 {uniq_name = "_QFindEnnd"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %nel32 = fir.load %nel#0 : !fir.ref<i32>
    %nelIdx = fir.convert %nel32 : (i32) -> index
    %nnd32 = fir.load %nnd#0 : !fir.ref<i32>
    %nndIdx = fir.convert %nnd32 : (i32) -> index
    %c4 = arith.constant 4 : index
    %s4nel = fir.shape %c4, %nelIdx : (index, index) -> !fir.shape<2>
    %snnd = fir.shape %nndIdx : (index) -> !fir.shape<1>
    %ielnd:2 = hlfir.declare %arg2(%s4nel) dummy_scope %0 arg 3 {uniq_name = "_QFindEielnd"} : (!fir.ref<!fir.array<4x?xi32>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xi32>>, !fir.ref<!fir.array<4x?xi32>>)
    %cnfx:2 = hlfir.declare %arg3(%s4nel) dummy_scope %0 arg 4 {uniq_name = "_QFindEcnfx"} : (!fir.ref<!fir.array<4x?xf64>>, !fir.shape<2>, !fir.dscope) -> (!fir.box<!fir.array<4x?xf64>>, !fir.ref<!fir.array<4x?xf64>>)
    %ndf:2 = hlfir.declare %arg4(%snnd) dummy_scope %0 arg 5 {uniq_name = "_QFindEndf"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %iel_a = fir.alloca i32
    %iel:2 = hlfir.declare %iel_a {uniq_name = "_QFindEiel"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %jj_a = fir.alloca i32
    %jj:2 = hlfir.declare %jj_a {uniq_name = "_QFindEjj"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %ind_a = fir.alloca i32
    %ind:2 = hlfir.declare %ind_a {uniq_name = "_QFindEind"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r0 = fir.do_loop %iv = %c1 to %nelIdx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %iel#0 : !fir.ref<i32>
      %r1 = fir.do_loop %jv = %c1 to %c4 step %c1 iter_args(%jacc = %c1_i32) -> (i32) {
        fir.store %jacc to %jj#0 : !fir.ref<i32>
        %jl = fir.load %jj#0 : !fir.ref<i32>
        %j64 = fir.convert %jl : (i32) -> i64
        %il = fir.load %iel#0 : !fir.ref<i32>
        %i64 = fir.convert %il : (i32) -> i64
        %md = hlfir.designate %ielnd#0 (%j64, %i64) : (!fir.box<!fir.array<4x?xi32>>, i64, i64) -> !fir.ref<i32>
        %mv = fir.load %md : !fir.ref<i32>
        hlfir.assign %mv to %ind#0 : i32, !fir.ref<i32>
        %cd = hlfir.designate %cnfx#0 (%j64, %i64) : (!fir.box<!fir.array<4x?xf64>>, i64, i64) -> !fir.ref<f64>
        %cv = fir.load %cd : !fir.ref<f64>
        %indv = fir.load %ind#0 : !fir.ref<i32>
        %ind64 = fir.convert %indv : (i32) -> i64
        %nd = hlfir.designate %ndf#0 (%ind64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
        %oldv = fir.load %nd : !fir.ref<f64>
        %sum = arith.addf %oldv, %cv : f64
        hlfir.assign %sum to %nd : f64, !fir.ref<f64>
        %jn = arith.addi %jl, %c1_i32 : i32
        fir.result %jn : i32
      }
      %il2 = fir.load %iel#0 : !fir.ref<i32>
      %in = arith.addi %il2, %c1_i32 : i32
      fir.result %in : i32
    }
    return
  }
}
