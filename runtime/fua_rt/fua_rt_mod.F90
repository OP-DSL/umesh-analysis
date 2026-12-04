!===-- fua_rt_mod.f90 - Portable Fortran interface to libfua_rt -----------===!
!
! Works with Intel ifort/ifx, Cray ftn, GNU gfortran, and LLVM flang.
! Uses explicit c_int32_t / c_int64_t kinds everywhere so user code compiled
! with -i8 / -r8 / -fdefault-integer-8 matches the C ABI cleanly.
! Pure Fortran 2003 (no `type(*)` / assumed-rank required, so derived types
! with type-bound procedures, finalizers, type parameters, and polymorphic
! CLASS arrays all work cleanly without compiler error #8894).
!===-----------------------------------------------------------------------===!

module fua_rt_mod
  use iso_c_binding, only: c_int32_t, c_int64_t, c_intptr_t
  implicit none
  private

  integer, parameter, public :: fua_rt_i4 = c_int32_t
  integer, parameter, public :: fua_rt_i8 = c_int64_t
  integer, parameter, public :: fua_rt_ptr = c_intptr_t

  public :: fua_rt_loop_enter
  public :: fua_rt_loop_exit
  public :: fua_rt_arg
  public :: fua_rt_arg_ptr
  public :: fua_rt_proc_enter
  public :: fua_rt_proc_exit
  public :: fua_rt_should_probe_map
  public :: fua_rt_probe_map
  public :: fua_rt_dump_now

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

  interface fua_rt_probe_map
    module procedure fua_rt_probe_map_i4_1d
    module procedure fua_rt_probe_map_i4_2d
    module procedure fua_rt_probe_map_i8_1d
    module procedure fua_rt_probe_map_i8_2d
  end interface fua_rt_probe_map

contains

  ! Record pointer + shape for any normal array (intrinsic, derived type with
  ! type-bound procedures / finalizers / type parameters, polymorphic CLASS,
  ! allocatable, pointer, assumed-shape, explicit-shape, component).
  ! Caller passes `shape(expr, kind=fua_rt_i8)` so we never use `type(*)`
  ! (avoiding Fortran C711 / Intel error #8894) and incur zero array copy-in.
  subroutine fua_rt_arg(loop_idx, slot, base_addr, shp, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_intptr_t), intent(in) :: base_addr
    integer(c_int64_t), intent(in) :: shp(:)
    integer(c_int64_t) :: dims(15), nelem
    integer(c_int32_t) :: rk, d
    rk = int(size(shp), c_int32_t)
    if (rk > 15_c_int32_t) rk = 15_c_int32_t
    dims = 0_c_int64_t
    if (rk > 0_c_int32_t) then
      dims(1:rk) = shp(1:rk)
      nelem = 1_c_int64_t
      do d = 1_c_int32_t, rk
        if (dims(d) <= 0_c_int64_t) then
          nelem = -1_c_int64_t
          exit
        end if
        nelem = nelem * dims(d)
      end do
    else
      nelem = 1_c_int64_t
    end if
    call fua_rt_record_arg_c(loop_idx, slot, base_addr, nelem, elem_bytes, &
                             rk, dims)
  end subroutine fua_rt_arg

  ! Pointer-only variant for assumed-size dummy arrays (`dimension(*)`)
  ! where calling Fortran `shape()` is disallowed.
  subroutine fua_rt_arg_ptr(loop_idx, slot, base_addr, elem_bytes)
    integer(c_int32_t), intent(in) :: loop_idx, slot, elem_bytes
    integer(c_intptr_t), intent(in) :: base_addr
    integer(c_int64_t) :: dims(1)
    dims(1) = -1_c_int64_t
    call fua_rt_record_arg_c(loop_idx, slot, base_addr, -1_c_int64_t, &
                             elem_bytes, 0_c_int32_t, dims)
  end subroutine fua_rt_arg_ptr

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
