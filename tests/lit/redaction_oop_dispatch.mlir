// CHECK-NOT: secret_oop_mod
// CHECK-NOT: secret_solver_type
// CHECK-NOT: secret_method_name
// CHECK-NOT: secret_field_alpha
// CHECK-NOT: _QM
// CHECK: fir.dispatch "meth_
// CHECK: fir.field_index f0, !fir.type<T_0001
// CHECK: fir.insert_value {{.*}}["f0", !fir.type<T_0001
module {
  func.func @_QMsecret_oop_modPcaller(
      %arg0: !fir.class<!fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>> {fir.bindc_name = "secret_obj"}) {
    %0 = fir.dummy_scope : !fir.dscope
    %obj:2 = hlfir.declare %arg0 dummy_scope %0 arg 1 {uniq_name = "_QMsecret_oop_modFcallerEsecret_obj"} : (!fir.class<!fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>>, !fir.dscope) -> (!fir.class<!fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>>, !fir.class<!fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>>)
    fir.dispatch "secret_method_name"(%obj#0 : !fir.class<!fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>>) (%obj#0 : !fir.class<!fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>>) {pass_arg_pos = 0 : i32}
    %fi = fir.field_index secret_field_alpha, !fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>
    %undef = fir.undefined !fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>
    %c = arith.constant 2.71828 : f64
    %ins = fir.insert_value %undef, %c, ["secret_field_alpha", !fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>] : (!fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>, f64) -> !fir.type<_QMsecret_oop_modTsecret_solver_type{secret_field_alpha:f64}>
    return
  }
}
