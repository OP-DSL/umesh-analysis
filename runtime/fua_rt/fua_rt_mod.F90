!===-- fua_rt_mod.F90 - Portable Fortran interface to libfua_rt -----------===!
!
! Works with Intel ifort/ifx, Cray ftn, GNU gfortran, and LLVM flang.
! Uses explicit c_int32_t / c_int64_t kinds everywhere so user code compiled
! with -i8 / -r8 / -fdefault-integer-8 matches the C ABI cleanly.
!
! Design guarantees:
!   - Zero `type(*)` / assumed-rank usage (avoids Fortran C711 / Intel #8894
!     on derived types with type-bound procedures, FINAL, PDTs, or CLASS).
!   - Zero calls to `loc()`, `shape()`, or `int()` at instrumented user call
!     sites, so user variables/arrays named `loc`, `shape`, or `int` never
!     shadow Fortran intrinsics (avoids Intel #6365 / #6634).
!   - Zero array copy-in (assumed-shape `class(*)` and assumed-size dummies).
!===-----------------------------------------------------------------------===!

module fua_rt_mod
  use iso_c_binding, only: &
      c_int8_t, c_int16_t, c_int32_t, c_int64_t, c_intptr_t, &
      c_float, c_double, c_float_complex, c_double_complex
  implicit none
  private

  integer, parameter, public :: fua_rt_i4 = c_int32_t
  integer, parameter, public :: fua_rt_i8 = c_int64_t
  integer, parameter, public :: fua_rt_ptr = c_intptr_t

  public :: fua_rt_i8_v
  public :: fua_rt_loop_enter
  public :: fua_rt_loop_enter_range
  public :: fua_rt_loop_exit
  public :: fua_rt_arg
  public :: fua_rt_arg_ptr
  public :: fua_rt_proc_enter
  public :: fua_rt_proc_exit
  public :: fua_rt_should_probe_map
  public :: fua_rt_probe_map
  public :: fua_rt_should_probe_csr
  public :: fua_rt_probe_csr
  public :: fua_rt_probe_csr_value
  public :: fua_rt_dump_now

  ! For `do c = MACRO(...)`, where the macro expands to `lb, ub` or
  ! `lb, ub, step`: the whole list is passed as the trailing arguments.
  interface fua_rt_loop_enter_range
    module procedure fua_rt_loop_enter_range_i4
    module procedure fua_rt_loop_enter_range_i8
  end interface fua_rt_loop_enter_range

  interface
    subroutine fua_rt_loop_enter(loop_idx, lb, ub, step) &
        bind(C, name="fua_rt_loop_enter")
      import :: c_int32_t, c_int64_t
      integer(c_int32_t), value :: loop_idx
      integer(c_int64_t), value :: lb, ub, step
    end subroutine fua_rt_loop_enter

    subroutine fua_rt_loop_exit(loop_idx) &
        bind(C, name="fua_rt_loop_exit")
      import :: c_int32_t
      integer(c_int32_t), value :: loop_idx
    end subroutine fua_rt_loop_exit

    subroutine fua_rt_record_arg_c(loop_idx, slot, base_addr, total_elems, &
        elem_bytes, rk, dims) bind(C, name="fua_rt_record_arg")
      import :: c_int32_t, c_int64_t, c_intptr_t
      integer(c_int32_t), value :: loop_idx, slot, elem_bytes, rk
      integer(c_intptr_t), value :: base_addr
      integer(c_int64_t), value :: total_elems
      integer(c_int64_t), intent(in) :: dims(*)
    end subroutine fua_rt_record_arg_c

    subroutine fua_rt_proc_enter(proc_idx) &
        bind(C, name="fua_rt_proc_enter")
      import :: c_int32_t
      integer(c_int32_t), value :: proc_idx
    end subroutine fua_rt_proc_enter

    subroutine fua_rt_proc_exit(proc_idx) &
        bind(C, name="fua_rt_proc_exit")
      import :: c_int32_t
      integer(c_int32_t), value :: proc_idx
    end subroutine fua_rt_proc_exit

    function fua_rt_should_probe_map(loop_idx, slot) result(res) &
        bind(C, name="fua_rt_should_probe_map")
      import :: c_int32_t
      integer(c_int32_t), value :: loop_idx, slot
      integer(c_int32_t) :: res
    end function fua_rt_should_probe_map

    function fua_rt_should_probe_csr_c(loop_idx) result(res) &
        bind(C, name="fua_rt_should_probe_csr")
      import :: c_int32_t
      integer(c_int32_t), value :: loop_idx
      integer(c_int32_t) :: res
    end function fua_rt_should_probe_csr_c

    subroutine fua_rt_probe_csr_c(loop_idx, lb, ub, row, col, col_base, ncol) &
        bind(C, name="fua_rt_probe_csr_c")
      import :: c_int32_t, c_int64_t
      integer(c_int32_t), value :: loop_idx
      integer(c_int64_t), value :: lb, ub, col_base, ncol
      integer(c_int32_t), intent(in) :: row(*), col(*)
    end subroutine fua_rt_probe_csr_c

    subroutine fua_rt_probe_csr_value_c(loop_idx, k, val, val_base, nval) &
        bind(C, name="fua_rt_probe_csr_value_c")
      import :: c_int32_t, c_int64_t, c_double
      integer(c_int32_t), value :: loop_idx, k
      integer(c_int64_t), value :: val_base, nval
      real(c_double), intent(in) :: val(*)
    end subroutine fua_rt_probe_csr_value_c

    subroutine fua_rt_probe_map_begin_c(loop_idx, slot, rk, total_elems) &
        bind(C, name="fua_rt_probe_map_begin")
      import :: c_int32_t, c_int64_t
      integer(c_int32_t), value :: loop_idx, slot, rk
      integer(c_int64_t), value :: total_elems
    end subroutine fua_rt_probe_map_begin_c

    subroutine fua_rt_probe_map_chunk_c(vals, nvals) &
        bind(C, name="fua_rt_probe_map_chunk_i64")
      import :: c_int32_t, c_int64_t
      integer(c_int64_t), intent(in) :: vals(*)
      integer(c_int32_t), value :: nvals
    end subroutine fua_rt_probe_map_chunk_c

    subroutine fua_rt_probe_map_end_c(loop_idx, slot) &
        bind(C, name="fua_rt_probe_map_end")
      import :: c_int32_t
      integer(c_int32_t), value :: loop_idx, slot
    end subroutine fua_rt_probe_map_end_c

    subroutine fua_rt_dump_now() bind(C, name="fua_rt_dump_now")
    end subroutine fua_rt_dump_now
  end interface

  ! Convert any scalar loop bound to c_int64_t without calling `int(...)` in
  ! user scope (avoids collisions when user code defines a variable `int`).
  interface fua_rt_i8_v
    module procedure fua_rt_i8_v_i1
    module procedure fua_rt_i8_v_i2
    module procedure fua_rt_i8_v_i4
    module procedure fua_rt_i8_v_i8
    module procedure fua_rt_i8_v_r4
    module procedure fua_rt_i8_v_r8
  end interface fua_rt_i8_v

  ! Record pointer + shape for any normal array (ranks 0..7, any intrinsic,
  ! derived type with TBP/FINAL/PDT, or polymorphic CLASS), with zero copy-in
  ! and zero `loc`/`shape`/`int` calls at the user call site.
  interface fua_rt_arg
    module procedure fua_rt_arg_0d
    module procedure fua_rt_arg_1d
    module procedure fua_rt_arg_2d
    module procedure fua_rt_arg_3d
    module procedure fua_rt_arg_4d
    module procedure fua_rt_arg_5d
    module procedure fua_rt_arg_6d
    module procedure fua_rt_arg_7d
  end interface fua_rt_arg

  ! Pointer-only variants for assumed-size dummy arrays (`dimension(*)`) where
  ! `shape()` and assumed-shape passing are disallowed.
  interface fua_rt_arg_ptr
    module procedure fua_rt_arg_ptr_raw
    module procedure fua_rt_arg_ptr_r8_1d
    module procedure fua_rt_arg_ptr_r8_2d
    module procedure fua_rt_arg_ptr_r8_3d
    module procedure fua_rt_arg_ptr_r8_4d
    module procedure fua_rt_arg_ptr_r4_1d
    module procedure fua_rt_arg_ptr_r4_2d
    module procedure fua_rt_arg_ptr_r4_3d
    module procedure fua_rt_arg_ptr_r4_4d
    module procedure fua_rt_arg_ptr_i4_1d
    module procedure fua_rt_arg_ptr_i4_2d
    module procedure fua_rt_arg_ptr_i4_3d
    module procedure fua_rt_arg_ptr_i4_4d
    module procedure fua_rt_arg_ptr_i8_1d
    module procedure fua_rt_arg_ptr_i8_2d
    module procedure fua_rt_arg_ptr_i8_3d
    module procedure fua_rt_arg_ptr_i8_4d
    module procedure fua_rt_arg_ptr_i2_1d
    module procedure fua_rt_arg_ptr_i2_2d
    module procedure fua_rt_arg_ptr_i1_1d
    module procedure fua_rt_arg_ptr_i1_2d
    module procedure fua_rt_arg_ptr_c8_1d
    module procedure fua_rt_arg_ptr_c8_2d
    module procedure fua_rt_arg_ptr_c8_3d
    module procedure fua_rt_arg_ptr_c4_1d
    module procedure fua_rt_arg_ptr_c4_2d
    module procedure fua_rt_arg_ptr_c4_3d
    module procedure fua_rt_arg_ptr_l4_1d
    module procedure fua_rt_arg_ptr_l4_2d
    module procedure fua_rt_arg_ptr_l8_1d
    module procedure fua_rt_arg_ptr_l8_2d
  end interface fua_rt_arg_ptr

  interface fua_rt_probe_csr_value
    module procedure fua_rt_probe_csr_value_r4
    module procedure fua_rt_probe_csr_value_r8
  end interface fua_rt_probe_csr_value

  interface fua_rt_probe_map
    module procedure fua_rt_probe_map_i4_1d
    module procedure fua_rt_probe_map_i4_2d
    module procedure fua_rt_probe_map_i8_1d
    module procedure fua_rt_probe_map_i8_2d
  end interface fua_rt_probe_map

contains


  logical function fua_rt_should_probe_csr(loop_idx)
    integer(c_int32_t), intent(in) :: loop_idx
    fua_rt_should_probe_csr = fua_rt_should_probe_csr_c(loop_idx) /= 0
  end function fua_rt_should_probe_csr

  ! Copies are allocated explicitly: allocation on assignment is an option of
  ! some compilers (Cray -e w, Intel -assume realloc_lhs).
  ! lb..ub: rows iterated. row_lb, col_lb: the arrays' own lower bounds.
  subroutine fua_rt_probe_csr(loop_idx, lb, ub, row, row_lb, col, col_lb)
    integer(c_int32_t), intent(in) :: loop_idx
    integer, intent(in) :: lb, ub, row_lb, col_lb
    integer(c_int32_t), intent(in) :: row(:), col(:)
    integer(c_int32_t), allocatable :: r(:), c(:)
    if (ub < lb .or. lb < row_lb) return
    if (ub + 1 - row_lb + 1 > size(row)) return
    allocate(r(ub - lb + 2), c(size(col)))
    r(:) = row(lb - row_lb + 1 : ub + 1 - row_lb + 1)
    c(:) = col
    call fua_rt_probe_csr_c(loop_idx, int(lb, c_int64_t), int(ub, c_int64_t), &
        r, c, int(col_lb, c_int64_t), size(col, kind=c_int64_t))
  end subroutine fua_rt_probe_csr

  subroutine fua_rt_probe_csr_value_r8(loop_idx, k, val, val_lb)
    integer(c_int32_t), intent(in) :: loop_idx, k
    real(c_double), intent(in) :: val(:)
    integer, intent(in) :: val_lb
    real(c_double), allocatable :: v(:)
    allocate(v(size(val)))
    v(:) = val
    call fua_rt_probe_csr_value_c(loop_idx, k, v, int(val_lb, c_int64_t), &
        size(val, kind=c_int64_t))
  end subroutine fua_rt_probe_csr_value_r8

  subroutine fua_rt_probe_csr_value_r4(loop_idx, k, val, val_lb)
    integer(c_int32_t), intent(in) :: loop_idx, k
    real(c_float), intent(in) :: val(:)
    integer, intent(in) :: val_lb
    real(c_double), allocatable :: v(:)
    allocate(v(size(val)))
    v(:) = real(val, c_double)
    call fua_rt_probe_csr_value_c(loop_idx, k, v, int(val_lb, c_int64_t), &
        size(val, kind=c_int64_t))
  end subroutine fua_rt_probe_csr_value_r4

  subroutine fua_rt_loop_enter_range_i4(loop_idx, lb, ub, step)
    integer(c_int32_t), intent(in) :: loop_idx
    integer(c_int32_t), intent(in) :: lb, ub
    integer(c_int32_t), intent(in), optional :: step
    integer(c_int64_t) :: st
    st = 1_c_int64_t
    if (present(step)) st = int(step, c_int64_t)
    call fua_rt_loop_enter(loop_idx, int(lb, c_int64_t), int(ub, c_int64_t), st)
  end subroutine fua_rt_loop_enter_range_i4

  subroutine fua_rt_loop_enter_range_i8(loop_idx, lb, ub, step)
    integer(c_int32_t), intent(in) :: loop_idx
    integer(c_int64_t), intent(in) :: lb, ub
    integer(c_int64_t), intent(in), optional :: step
    integer(c_int64_t) :: st
    st = 1_c_int64_t
    if (present(step)) st = step
    call fua_rt_loop_enter(loop_idx, lb, ub, st)
  end subroutine fua_rt_loop_enter_range_i8

  pure function fua_rt_i8_v_i1(x) result(r)
    integer(c_int8_t), intent(in) :: x
    integer(c_int64_t) :: r
    r = int(x, c_int64_t)
  end function fua_rt_i8_v_i1

  pure function fua_rt_i8_v_i2(x) result(r)
    integer(c_int16_t), intent(in) :: x
    integer(c_int64_t) :: r
    r = int(x, c_int64_t)
  end function fua_rt_i8_v_i2

  pure function fua_rt_i8_v_i4(x) result(r)
    integer(c_int32_t), intent(in) :: x
    integer(c_int64_t) :: r
    r = int(x, c_int64_t)
  end function fua_rt_i8_v_i4

  pure function fua_rt_i8_v_i8(x) result(r)
    integer(c_int64_t), intent(in) :: x
    integer(c_int64_t) :: r
    r = x
  end function fua_rt_i8_v_i8

  pure function fua_rt_i8_v_r4(x) result(r)
    real(c_float), intent(in) :: x
    integer(c_int64_t) :: r
    r = int(x, c_int64_t)
  end function fua_rt_i8_v_r4

  pure function fua_rt_i8_v_r8(x) result(r)
    real(c_double), intent(in) :: x
    integer(c_int64_t) :: r
    r = int(x, c_int64_t)
  end function fua_rt_i8_v_r8

  subroutine fua_rt_compute_nelem(rk, dims, nelem)
    integer(c_int32_t), intent(in) :: rk
    integer(c_int64_t), intent(in) :: dims(15)
    integer(c_int64_t), intent(out) :: nelem
    integer(c_int32_t) :: d
    nelem = 1_c_int64_t
    do d = 1_c_int32_t, rk
      if (dims(d) <= 0_c_int64_t) then
        nelem = -1_c_int64_t
        return
      end if
      nelem = nelem * dims(d)
    end do
  end subroutine fua_rt_compute_nelem

  subroutine fua_rt_arg_0d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a
    integer(c_int64_t) :: dims(15)
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    select type (a)
    type is (real(c_double))
      addr = int(loc(a), c_intptr_t)
    type is (real(c_float))
      addr = int(loc(a), c_intptr_t)
    type is (integer(c_int32_t))
      addr = int(loc(a), c_intptr_t)
    type is (integer(c_int64_t))
      addr = int(loc(a), c_intptr_t)
    type is (integer(c_int16_t))
      addr = int(loc(a), c_intptr_t)
    type is (integer(c_int8_t))
      addr = int(loc(a), c_intptr_t)
    type is (complex(c_double_complex))
      addr = int(loc(a), c_intptr_t)
    type is (complex(c_float_complex))
      addr = int(loc(a), c_intptr_t)
    type is (logical(4))
      addr = int(loc(a), c_intptr_t)
    type is (logical(8))
      addr = int(loc(a), c_intptr_t)
    type is (character(*))
      addr = int(loc(a), c_intptr_t)
    class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
      addr = int(loc(a), c_intptr_t)
#else
      addr = 0_c_intptr_t
#endif
    end select
    call fua_rt_record_arg_c(loop_idx, slot, addr, 1_c_int64_t, elem_bytes, &
                             0_c_int32_t, dims)
  end subroutine fua_rt_arg_0d

  subroutine fua_rt_arg_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a(:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    dims(1:1) = shape(a, kind=c_int64_t)
    call fua_rt_compute_nelem(1_c_int32_t, dims, nelem)
    addr = 0_c_intptr_t
    if (nelem > 0_c_int64_t) then
      select type (a)
      type is (real(c_double))
        addr = int(loc(a(1)), c_intptr_t)
      type is (real(c_float))
        addr = int(loc(a(1)), c_intptr_t)
      type is (integer(c_int32_t))
        addr = int(loc(a(1)), c_intptr_t)
      type is (integer(c_int64_t))
        addr = int(loc(a(1)), c_intptr_t)
      type is (integer(c_int16_t))
        addr = int(loc(a(1)), c_intptr_t)
      type is (integer(c_int8_t))
        addr = int(loc(a(1)), c_intptr_t)
      type is (complex(c_double_complex))
        addr = int(loc(a(1)), c_intptr_t)
      type is (complex(c_float_complex))
        addr = int(loc(a(1)), c_intptr_t)
      type is (logical(4))
        addr = int(loc(a(1)), c_intptr_t)
      type is (logical(8))
        addr = int(loc(a(1)), c_intptr_t)
      type is (character(*))
        addr = int(loc(a(1)), c_intptr_t)
      class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
        addr = int(loc(a(1)), c_intptr_t)
#endif
      end select
    end if
    call fua_rt_record_arg_c(loop_idx, slot, addr, nelem, elem_bytes, &
                             1_c_int32_t, dims)
  end subroutine fua_rt_arg_1d

  subroutine fua_rt_arg_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a(:,:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    dims(1:2) = shape(a, kind=c_int64_t)
    call fua_rt_compute_nelem(2_c_int32_t, dims, nelem)
    addr = 0_c_intptr_t
    if (nelem > 0_c_int64_t) then
      select type (a)
      type is (real(c_double))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (real(c_float))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (integer(c_int32_t))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (integer(c_int64_t))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (integer(c_int16_t))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (integer(c_int8_t))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (complex(c_double_complex))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (complex(c_float_complex))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (logical(4))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (logical(8))
        addr = int(loc(a(1,1)), c_intptr_t)
      type is (character(*))
        addr = int(loc(a(1,1)), c_intptr_t)
      class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
        addr = int(loc(a(1,1)), c_intptr_t)
#endif
      end select
    end if
    call fua_rt_record_arg_c(loop_idx, slot, addr, nelem, elem_bytes, &
                             2_c_int32_t, dims)
  end subroutine fua_rt_arg_2d

  subroutine fua_rt_arg_3d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a(:,:,:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    dims(1:3) = shape(a, kind=c_int64_t)
    call fua_rt_compute_nelem(3_c_int32_t, dims, nelem)
    addr = 0_c_intptr_t
    if (nelem > 0_c_int64_t) then
      select type (a)
      type is (real(c_double))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (real(c_float))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (integer(c_int32_t))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (integer(c_int64_t))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (integer(c_int16_t))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (integer(c_int8_t))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (complex(c_double_complex))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (complex(c_float_complex))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (logical(4))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (logical(8))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      type is (character(*))
        addr = int(loc(a(1,1,1)), c_intptr_t)
      class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
        addr = int(loc(a(1,1,1)), c_intptr_t)
#endif
      end select
    end if
    call fua_rt_record_arg_c(loop_idx, slot, addr, nelem, elem_bytes, &
                             3_c_int32_t, dims)
  end subroutine fua_rt_arg_3d

  subroutine fua_rt_arg_4d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a(:,:,:,:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    dims(1:4) = shape(a, kind=c_int64_t)
    call fua_rt_compute_nelem(4_c_int32_t, dims, nelem)
    addr = 0_c_intptr_t
    if (nelem > 0_c_int64_t) then
      select type (a)
      type is (real(c_double))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (real(c_float))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (integer(c_int32_t))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (integer(c_int64_t))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (integer(c_int16_t))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (integer(c_int8_t))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (complex(c_double_complex))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (complex(c_float_complex))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (logical(4))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (logical(8))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      type is (character(*))
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
      class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
        addr = int(loc(a(1,1,1,1)), c_intptr_t)
#endif
      end select
    end if
    call fua_rt_record_arg_c(loop_idx, slot, addr, nelem, elem_bytes, &
                             4_c_int32_t, dims)
  end subroutine fua_rt_arg_4d

  subroutine fua_rt_arg_5d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a(:,:,:,:,:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    dims(1:5) = shape(a, kind=c_int64_t)
    call fua_rt_compute_nelem(5_c_int32_t, dims, nelem)
    addr = 0_c_intptr_t
    if (nelem > 0_c_int64_t) then
      select type (a)
      type is (real(c_double))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (real(c_float))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int32_t))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int64_t))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int16_t))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int8_t))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (complex(c_double_complex))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (complex(c_float_complex))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (logical(4))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (logical(8))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      type is (character(*))
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
      class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
        addr = int(loc(a(1,1,1,1,1)), c_intptr_t)
#endif
      end select
    end if
    call fua_rt_record_arg_c(loop_idx, slot, addr, nelem, elem_bytes, &
                             5_c_int32_t, dims)
  end subroutine fua_rt_arg_5d

  subroutine fua_rt_arg_6d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a(:,:,:,:,:,:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    dims(1:6) = shape(a, kind=c_int64_t)
    call fua_rt_compute_nelem(6_c_int32_t, dims, nelem)
    addr = 0_c_intptr_t
    if (nelem > 0_c_int64_t) then
      select type (a)
      type is (real(c_double))
        addr = int(loc(a(1,1,1,1,1,1)), c_intptr_t)
      type is (real(c_float))
        addr = int(loc(a(1,1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int32_t))
        addr = int(loc(a(1,1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int64_t))
        addr = int(loc(a(1,1,1,1,1,1)), c_intptr_t)
      type is (complex(c_double_complex))
        addr = int(loc(a(1,1,1,1,1,1)), c_intptr_t)
      type is (complex(c_float_complex))
        addr = int(loc(a(1,1,1,1,1,1)), c_intptr_t)
      class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
        addr = int(loc(a(1,1,1,1,1,1)), c_intptr_t)
#endif
      end select
    end if
    call fua_rt_record_arg_c(loop_idx, slot, addr, nelem, elem_bytes, &
                             6_c_int32_t, dims)
  end subroutine fua_rt_arg_6d

  subroutine fua_rt_arg_7d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    class(*), intent(in) :: a(:,:,:,:,:,:,:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_intptr_t) :: addr
    dims = 0_c_int64_t
    dims(1:7) = shape(a, kind=c_int64_t)
    call fua_rt_compute_nelem(7_c_int32_t, dims, nelem)
    addr = 0_c_intptr_t
    if (nelem > 0_c_int64_t) then
      select type (a)
      type is (real(c_double))
        addr = int(loc(a(1,1,1,1,1,1,1)), c_intptr_t)
      type is (real(c_float))
        addr = int(loc(a(1,1,1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int32_t))
        addr = int(loc(a(1,1,1,1,1,1,1)), c_intptr_t)
      type is (integer(c_int64_t))
        addr = int(loc(a(1,1,1,1,1,1,1)), c_intptr_t)
      type is (complex(c_double_complex))
        addr = int(loc(a(1,1,1,1,1,1,1)), c_intptr_t)
      type is (complex(c_float_complex))
        addr = int(loc(a(1,1,1,1,1,1,1)), c_intptr_t)
      class default
#ifndef FUA_RT_NO_CLASS_DEFAULT_LOC
        addr = int(loc(a(1,1,1,1,1,1,1)), c_intptr_t)
#endif
      end select
    end if
    call fua_rt_record_arg_c(loop_idx, slot, addr, nelem, elem_bytes, &
                             7_c_int32_t, dims)
  end subroutine fua_rt_arg_7d

  ! Assumed-size pointer-only helpers
  subroutine fua_rt_arg_ptr_raw(loop_idx, slot, base_addr, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_intptr_t), intent(in) :: base_addr
    integer(c_int64_t) :: dims(1)
    dims(1) = -1_c_int64_t
    call fua_rt_record_arg_c(loop_idx, slot, base_addr, -1_c_int64_t, &
                             elem_bytes, 0_c_int32_t, dims)
  end subroutine fua_rt_arg_ptr_raw

  subroutine fua_rt_arg_ptr_r8_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_double), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r8_1d

  subroutine fua_rt_arg_ptr_r8_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_double), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r8_2d

  subroutine fua_rt_arg_ptr_r8_3d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_double), intent(in) :: a(1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r8_3d

  subroutine fua_rt_arg_ptr_r8_4d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_double), intent(in) :: a(1,1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r8_4d

  subroutine fua_rt_arg_ptr_r4_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_float), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r4_1d

  subroutine fua_rt_arg_ptr_r4_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_float), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r4_2d

  subroutine fua_rt_arg_ptr_r4_3d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_float), intent(in) :: a(1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r4_3d

  subroutine fua_rt_arg_ptr_r4_4d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    real(c_float), intent(in) :: a(1,1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_r4_4d

  subroutine fua_rt_arg_ptr_i4_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int32_t), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i4_1d

  subroutine fua_rt_arg_ptr_i4_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int32_t), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i4_2d

  subroutine fua_rt_arg_ptr_i4_3d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int32_t), intent(in) :: a(1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i4_3d

  subroutine fua_rt_arg_ptr_i4_4d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int32_t), intent(in) :: a(1,1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i4_4d

  subroutine fua_rt_arg_ptr_i8_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int64_t), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i8_1d

  subroutine fua_rt_arg_ptr_i8_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int64_t), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i8_2d

  subroutine fua_rt_arg_ptr_i8_3d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int64_t), intent(in) :: a(1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i8_3d

  subroutine fua_rt_arg_ptr_i8_4d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int64_t), intent(in) :: a(1,1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i8_4d

  subroutine fua_rt_arg_ptr_i2_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int16_t), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i2_1d

  subroutine fua_rt_arg_ptr_i2_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int16_t), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i2_2d

  subroutine fua_rt_arg_ptr_i1_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int8_t), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i1_1d

  subroutine fua_rt_arg_ptr_i1_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_int8_t), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_i1_2d

  subroutine fua_rt_arg_ptr_c8_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    complex(c_double_complex), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_c8_1d

  subroutine fua_rt_arg_ptr_c8_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    complex(c_double_complex), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_c8_2d

  subroutine fua_rt_arg_ptr_c8_3d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    complex(c_double_complex), intent(in) :: a(1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_c8_3d

  subroutine fua_rt_arg_ptr_c4_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    complex(c_float_complex), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_c4_1d

  subroutine fua_rt_arg_ptr_c4_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    complex(c_float_complex), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_c4_2d

  subroutine fua_rt_arg_ptr_c4_3d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    complex(c_float_complex), intent(in) :: a(1,1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_c4_3d

  subroutine fua_rt_arg_ptr_l4_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    logical(4), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_l4_1d

  subroutine fua_rt_arg_ptr_l4_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    logical(4), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_l4_2d

  subroutine fua_rt_arg_ptr_l8_1d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    logical(8), intent(in) :: a(*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_l8_1d

  subroutine fua_rt_arg_ptr_l8_2d(loop_idx, slot, a, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    logical(8), intent(in) :: a(1,*)
    call fua_rt_arg_ptr_raw(loop_idx, slot, int(loc(a(1,1)), c_intptr_t), elem_bytes)
  end subroutine fua_rt_arg_ptr_l8_2d

  subroutine fua_rt_probe_map_i4_1d(loop_idx, slot, a)
    integer(c_int32_t), intent(in) :: loop_idx, slot
    integer(c_int32_t), intent(in) :: a(:)
    integer(c_int64_t) :: buf(4096)
    integer(c_int64_t) :: n, i
    integer(c_int32_t) :: nb
    n = size(a, kind=c_int64_t)
    if (n <= 0_c_int64_t) return
    call fua_rt_probe_map_begin_c(loop_idx, slot, 1_c_int32_t, n)
    nb = 0_c_int32_t
    do i = 1_c_int64_t, n
      nb = nb + 1_c_int32_t
      buf(nb) = int(a(i), c_int64_t)
      if (nb == 4096_c_int32_t) then
        call fua_rt_probe_map_chunk_c(buf, nb)
        nb = 0_c_int32_t
      end if
    end do
    if (nb > 0_c_int32_t) call fua_rt_probe_map_chunk_c(buf, nb)
    call fua_rt_probe_map_end_c(loop_idx, slot)
  end subroutine fua_rt_probe_map_i4_1d

  subroutine fua_rt_probe_map_i4_2d(loop_idx, slot, a)
    integer(c_int32_t), intent(in) :: loop_idx, slot
    integer(c_int32_t), intent(in) :: a(:,:)
    integer(c_int64_t) :: buf(4096)
    integer(c_int64_t) :: n1, n2, i, j
    integer(c_int32_t) :: nb
    n1 = size(a, 1, kind=c_int64_t)
    n2 = size(a, 2, kind=c_int64_t)
    if (n1 <= 0_c_int64_t .or. n2 <= 0_c_int64_t) return
    call fua_rt_probe_map_begin_c(loop_idx, slot, 2_c_int32_t, n1 * n2)
    nb = 0_c_int32_t
    do j = 1_c_int64_t, n2
      do i = 1_c_int64_t, n1
        nb = nb + 1_c_int32_t
        buf(nb) = int(a(i, j), c_int64_t)
        if (nb == 4096_c_int32_t) then
          call fua_rt_probe_map_chunk_c(buf, nb)
          nb = 0_c_int32_t
        end if
      end do
    end do
    if (nb > 0_c_int32_t) call fua_rt_probe_map_chunk_c(buf, nb)
    call fua_rt_probe_map_end_c(loop_idx, slot)
  end subroutine fua_rt_probe_map_i4_2d

  subroutine fua_rt_probe_map_i8_1d(loop_idx, slot, a)
    integer(c_int32_t), intent(in) :: loop_idx, slot
    integer(c_int64_t), intent(in) :: a(:)
    integer(c_int64_t) :: buf(4096)
    integer(c_int64_t) :: n, i
    integer(c_int32_t) :: nb
    n = size(a, kind=c_int64_t)
    if (n <= 0_c_int64_t) return
    call fua_rt_probe_map_begin_c(loop_idx, slot, 1_c_int32_t, n)
    nb = 0_c_int32_t
    do i = 1_c_int64_t, n
      nb = nb + 1_c_int32_t
      buf(nb) = a(i)
      if (nb == 4096_c_int32_t) then
        call fua_rt_probe_map_chunk_c(buf, nb)
        nb = 0_c_int32_t
      end if
    end do
    if (nb > 0_c_int32_t) call fua_rt_probe_map_chunk_c(buf, nb)
    call fua_rt_probe_map_end_c(loop_idx, slot)
  end subroutine fua_rt_probe_map_i8_1d

  subroutine fua_rt_probe_map_i8_2d(loop_idx, slot, a)
    integer(c_int32_t), intent(in) :: loop_idx, slot
    integer(c_int64_t), intent(in) :: a(:,:)
    integer(c_int64_t) :: buf(4096)
    integer(c_int64_t) :: n1, n2, i, j
    integer(c_int32_t) :: nb
    n1 = size(a, 1, kind=c_int64_t)
    n2 = size(a, 2, kind=c_int64_t)
    if (n1 <= 0_c_int64_t .or. n2 <= 0_c_int64_t) return
    call fua_rt_probe_map_begin_c(loop_idx, slot, 2_c_int32_t, n1 * n2)
    nb = 0_c_int32_t
    do j = 1_c_int64_t, n2
      do i = 1_c_int64_t, n1
        nb = nb + 1_c_int32_t
        buf(nb) = a(i, j)
        if (nb == 4096_c_int32_t) then
          call fua_rt_probe_map_chunk_c(buf, nb)
          nb = 0_c_int32_t
        end if
      end do
    end do
    if (nb > 0_c_int32_t) call fua_rt_probe_map_chunk_c(buf, nb)
    call fua_rt_probe_map_end_c(loop_idx, slot)
  end subroutine fua_rt_probe_map_i8_2d

end module fua_rt_mod
