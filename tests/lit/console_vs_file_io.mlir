// CHECK-LABEL: op2map.catalog "single_tu"
// CHECK: op2map.loop @console_print_kernel_loop_1
// CHECK-SAME: classification = #op2map.cls<op2_conformant>
// CHECK-SAME: W_CONSOLE_IO_IN_LOOP
// CHECK-NOT: E_IO_IN_LOOP
// CHECK: op2map.loop @file_write_kernel_loop_1
// CHECK-SAME: classification = #op2map.cls<non_op2>
// CHECK-SAME: E_IO_IN_LOOP
module {
  func.func private @_FortranAioBeginExternalListOutput(i32, !fir.ref<i8>, i32) -> !fir.ref<i8>
  func.func private @_FortranAioOutputReal64(!fir.ref<i8>, f64) -> i1
  func.func private @_FortranAioEndIoStatement(!fir.ref<i8>) -> i32

  // 1. Console print / write(*, *) (unit 6) inside an OP2-conformant mesh loop -> op2_conformant + W_CONSOLE_IO_IN_LOOP!
  func.func @console_print_kernel(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                                  %arg1: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "rho"},
                                  %arg2: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "p"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFcpEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %rho:2 = hlfir.declare %arg1(%sn) dummy_scope %0 arg 2 {uniq_name = "_QFcpErho"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %p:2 = hlfir.declare %arg2(%sn) dummy_scope %0 arg 3 {uniq_name = "_QFcpEp"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %ii_a = fir.alloca i32
    %ii:2 = hlfir.declare %ii_a {uniq_name = "_QFcpEii"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %c6_i32 = arith.constant 6 : i32
    %c10_i32 = arith.constant 10 : i32
    %null = fir.zero_bits !fir.ref<i8>
    %two = arith.constant 2.0 : f64
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %ii#0 : !fir.ref<i32>
      %il = fir.load %ii#0 : !fir.ref<i32>
      %i64 = fir.convert %il : (i32) -> i64
      %rd = hlfir.designate %rho#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %rv = fir.load %rd : !fir.ref<f64>
      %cookie = fir.call @_FortranAioBeginExternalListOutput(%c6_i32, %null, %c10_i32) : (i32, !fir.ref<i8>, i32) -> !fir.ref<i8>
      %o1 = fir.call @_FortranAioOutputReal64(%cookie, %rv) : (!fir.ref<i8>, f64) -> i1
      %o2 = fir.call @_FortranAioEndIoStatement(%cookie) : (!fir.ref<i8>) -> i32
      %pv = arith.mulf %rv, %two : f64
      %pd = hlfir.designate %p#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      hlfir.assign %pv to %pd : f64, !fir.ref<f64>
      %in = arith.addi %il, %c1_i32 : i32
      fir.result %in : i32
    }
    return
  }

  // 2. External file write (unit 15) inside a mesh loop -> still non_op2 + E_IO_IN_LOOP!
  func.func @file_write_kernel(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                               %arg1: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "rho"},
                               %arg2: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "p"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QFfwEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %nel#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %rho:2 = hlfir.declare %arg1(%sn) dummy_scope %0 arg 2 {uniq_name = "_QFfwErho"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %p:2 = hlfir.declare %arg2(%sn) dummy_scope %0 arg 3 {uniq_name = "_QFfwEp"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %ii_a = fir.alloca i32
    %ii:2 = hlfir.declare %ii_a {uniq_name = "_QFfwEii"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %c15_i32 = arith.constant 15 : i32
    %c20_i32 = arith.constant 20 : i32
    %null = fir.zero_bits !fir.ref<i8>
    %two = arith.constant 2.0 : f64
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %ii#0 : !fir.ref<i32>
      %il = fir.load %ii#0 : !fir.ref<i32>
      %i64 = fir.convert %il : (i32) -> i64
      %rd = hlfir.designate %rho#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %rv = fir.load %rd : !fir.ref<f64>
      %cookie = fir.call @_FortranAioBeginExternalListOutput(%c15_i32, %null, %c20_i32) : (i32, !fir.ref<i8>, i32) -> !fir.ref<i8>
      %o1 = fir.call @_FortranAioOutputReal64(%cookie, %rv) : (!fir.ref<i8>, f64) -> i1
      %o2 = fir.call @_FortranAioEndIoStatement(%cookie) : (!fir.ref<i8>) -> i32
      %pv = arith.mulf %rv, %two : f64
      %pd = hlfir.designate %p#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      hlfir.assign %pv to %pd : f64, !fir.ref<f64>
      %in = arith.addi %il, %c1_i32 : i32
      fir.result %in : i32
    }
    return
  }
}
