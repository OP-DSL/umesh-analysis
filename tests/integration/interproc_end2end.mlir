module {
  // Helper called inside polymorphic loop: clamps mat_id and indirectly reads mat_table(imat)
  func.func @_QMsecret_eosPeval_eos(%arg0: !fir.ref<i32> {fir.bindc_name = "secret_mat_id"},
                                    %arg1: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "secret_mat_table"},
                                    %arg2: !fir.ref<f64> {fir.bindc_name = "secret_out_p"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %mat:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QMsecret_eosFeval_eosEsecret_mat_id"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c16 = arith.constant 16 : index
    %s1 = fir.shape %c16 : (index) -> !fir.shape<1>
    %tbl:2 = hlfir.declare %arg1(%s1) dummy_scope %0 arg 2 {uniq_name = "_QMsecret_eosFeval_eosEsecret_mat_table"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %outp:2 = hlfir.declare %arg2 dummy_scope %0 arg 3 {uniq_name = "_QMsecret_eosFeval_eosEsecret_out_p"} : (!fir.ref<f64>, !fir.dscope) -> (!fir.ref<f64>, !fir.ref<f64>)
    %imat_a = fir.alloca i32
    %imat:2 = hlfir.declare %imat_a {uniq_name = "_QMsecret_eosFeval_eosEimat"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %m0 = fir.load %mat#0 : !fir.ref<i32>
    %c0 = arith.constant 0 : i32
    %mcl = arith.maxsi %m0, %c0 : i32
    hlfir.assign %mcl to %imat#0 : i32, !fir.ref<i32>
    %mv = fir.load %imat#0 : !fir.ref<i32>
    %m64 = fir.convert %mv : (i32) -> i64
    %td = hlfir.designate %tbl#0 (%m64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
    %tv = fir.load %td : !fir.ref<f64>
    hlfir.assign %tv to %outp#0 : f64, !fir.ref<f64>
    return
  }

  // Polymorphic kernel invoked on both cells (nel) and components (ncp)
  func.func @_QMsecret_eosPpoly_eos(%arg0: !fir.ref<i32> {fir.bindc_name = "nsize"},
                                    %arg1: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "imat"},
                                    %arg2: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "pres"},
                                    %arg3: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "secret_mat_table"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %n:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QMsecret_eosFpoly_eosEnsize"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %n32 = fir.load %n#0 : !fir.ref<i32>
    %nidx = fir.convert %n32 : (i32) -> index
    %sn = fir.shape %nidx : (index) -> !fir.shape<1>
    %imat:2 = hlfir.declare %arg1(%sn) dummy_scope %0 arg 2 {uniq_name = "_QMsecret_eosFpoly_eosEimat"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %pres:2 = hlfir.declare %arg2(%sn) dummy_scope %0 arg 3 {uniq_name = "_QMsecret_eosFpoly_eosEpres"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %c16 = arith.constant 16 : index
    %sm = fir.shape %c16 : (index) -> !fir.shape<1>
    %tbl:2 = hlfir.declare %arg3(%sm) dummy_scope %0 arg 4 {uniq_name = "_QMsecret_eosFpoly_eosEsecret_mat_table"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %ii_a = fir.alloca i32
    %ii:2 = hlfir.declare %ii_a {uniq_name = "_QMsecret_eosFpoly_eosEii"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r = fir.do_loop %iv = %c1 to %nidx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %ii#0 : !fir.ref<i32>
      %il = fir.load %ii#0 : !fir.ref<i32>
      %i64 = fir.convert %il : (i32) -> i64
      %md = hlfir.designate %imat#0 (%i64) : (!fir.box<!fir.array<?xi32>>, i64) -> !fir.ref<i32>
      %pd = hlfir.designate %pres#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      fir.call @_QMsecret_eosPeval_eos(%md, %tbl#1, %pd) : (!fir.ref<i32>, !fir.ref<!fir.array<?xf64>>, !fir.ref<f64>) -> ()
      %in = arith.addi %il, %c1_i32 : i32
      fir.result %in : i32
    }
    return
  }

  // Driver calling @poly_eos on both nel and ncp + a non-OP2 double-indirection loop
  func.func @_QMsecret_driverPstep(%arg0: !fir.ref<i32> {fir.bindc_name = "nel"},
                                   %arg1: !fir.ref<i32> {fir.bindc_name = "ncp"},
                                   %arg2: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "secret_elmat"},
                                   %arg3: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "secret_elpres"},
                                   %arg4: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "secret_cpmat"},
                                   %arg5: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "secret_cppres"},
                                   %arg6: !fir.ref<!fir.array<?xf64>> {fir.bindc_name = "secret_mat_table"},
                                   %arg7: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "secret_map_a"},
                                   %arg8: !fir.ref<!fir.array<?xi32>> {fir.bindc_name = "secret_map_b"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %nel:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QMsecret_driverFstepEnel"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %ncp:2 = hlfir.declare %arg1 dummy_scope %0 arg 2 {uniq_name = "_QMsecret_driverFstepEncp"} : (!fir.ref<i32>, !fir.dscope) -> (!fir.ref<i32>, !fir.ref<i32>)
    %nel32 = fir.load %nel#0 : !fir.ref<i32>
    %nelIdx = fir.convert %nel32 : (i32) -> index
    %ncp32 = fir.load %ncp#0 : !fir.ref<i32>
    %ncpIdx = fir.convert %ncp32 : (i32) -> index
    %snel = fir.shape %nelIdx : (index) -> !fir.shape<1>
    %sncp = fir.shape %ncpIdx : (index) -> !fir.shape<1>
    %c16 = arith.constant 16 : index
    %smat = fir.shape %c16 : (index) -> !fir.shape<1>
    %elmat:2 = hlfir.declare %arg2(%snel) dummy_scope %0 arg 3 {uniq_name = "_QMsecret_driverFstepEsecret_elmat"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %elpres:2 = hlfir.declare %arg3(%snel) dummy_scope %0 arg 4 {uniq_name = "_QMsecret_driverFstepEsecret_elpres"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %cpmat:2 = hlfir.declare %arg4(%sncp) dummy_scope %0 arg 5 {uniq_name = "_QMsecret_driverFstepEsecret_cpmat"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %cppres:2 = hlfir.declare %arg5(%sncp) dummy_scope %0 arg 6 {uniq_name = "_QMsecret_driverFstepEsecret_cppres"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %tbl:2 = hlfir.declare %arg6(%smat) dummy_scope %0 arg 7 {uniq_name = "_QMsecret_driverFstepEsecret_mat_table"} : (!fir.ref<!fir.array<?xf64>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>)
    %mapa:2 = hlfir.declare %arg7(%snel) dummy_scope %0 arg 8 {uniq_name = "_QMsecret_driverFstepEsecret_map_a"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)
    %mapb:2 = hlfir.declare %arg8(%snel) dummy_scope %0 arg 9 {uniq_name = "_QMsecret_driverFstepEsecret_map_b"} : (!fir.ref<!fir.array<?xi32>>, !fir.shape<1>, !fir.dscope) -> (!fir.box<!fir.array<?xi32>>, !fir.ref<!fir.array<?xi32>>)

    // Call 1: on nel
    fir.call @_QMsecret_eosPpoly_eos(%nel#1, %elmat#1, %elpres#1, %tbl#1) : (!fir.ref<i32>, !fir.ref<!fir.array<?xi32>>, !fir.ref<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>) -> ()
    // Call 2: on ncp
    fir.call @_QMsecret_eosPpoly_eos(%ncp#1, %cpmat#1, %cppres#1, %tbl#1) : (!fir.ref<i32>, !fir.ref<!fir.array<?xi32>>, !fir.ref<!fir.array<?xf64>>, !fir.ref<!fir.array<?xf64>>) -> ()

    // Non-OP2 double indirection loop: elpres(i) = elpres(map_b(map_a(i)))
    %ii_a = fir.alloca i32
    %ii:2 = hlfir.declare %ii_a {uniq_name = "_QMsecret_driverFstepEii"} : (!fir.ref<i32>) -> (!fir.ref<i32>, !fir.ref<i32>)
    %c1 = arith.constant 1 : index
    %c1_i32 = arith.constant 1 : i32
    %r = fir.do_loop %iv = %c1 to %nelIdx step %c1 iter_args(%acc = %c1_i32) -> (i32) {
      fir.store %acc to %ii#0 : !fir.ref<i32>
      %il = fir.load %ii#0 : !fir.ref<i32>
      %i64 = fir.convert %il : (i32) -> i64
      %ad = hlfir.designate %mapa#0 (%i64) : (!fir.box<!fir.array<?xi32>>, i64) -> !fir.ref<i32>
      %av = fir.load %ad : !fir.ref<i32>
      %a64 = fir.convert %av : (i32) -> i64
      %bd = hlfir.designate %mapb#0 (%a64) : (!fir.box<!fir.array<?xi32>>, i64) -> !fir.ref<i32>
      %bv = fir.load %bd : !fir.ref<i32>
      %b64 = fir.convert %bv : (i32) -> i64
      %src = hlfir.designate %elpres#0 (%b64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      %val = fir.load %src : !fir.ref<f64>
      %dst = hlfir.designate %elpres#0 (%i64) : (!fir.box<!fir.array<?xf64>>, i64) -> !fir.ref<f64>
      hlfir.assign %val to %dst : f64, !fir.ref<f64>
      %in = arith.addi %il, %c1_i32 : i32
      fir.result %in : i32
    }
    return
  }
}
