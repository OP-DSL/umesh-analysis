! Fixture for run_ownership.py. Loops over edges and cells would run on the
! device; two host accesses in between need host_begin/host_end.
module own_mod
  implicit none
  type :: cell_data_t
    real(8), allocatable :: q(:), res(:), vol(:)
  end type
contains
  subroutine edge_flux(d, a, b, w)
    type(cell_data_t), intent(inout) :: d
    integer, intent(in) :: a, b
    real(8), intent(in) :: w
    real(8) :: f
    f = w * (d%q(a) - d%q(b))
    d%res(a) = d%res(a) - f
    d%res(b) = d%res(b) + f
  end subroutine

  subroutine residual(ne, nc, e2c, w, d)
    integer, intent(in) :: ne, nc, e2c(2, ne)
    real(8), intent(in) :: w(ne)
    type(cell_data_t), intent(inout) :: d
    integer :: e
    do e = 1, ne
      call edge_flux(d, e2c(1, e), e2c(2, e), w(e))
    end do
  end subroutine

  subroutine update(nc, d)
    integer, intent(in) :: nc
    type(cell_data_t), intent(inout) :: d
    integer :: c
    do c = 1, nc
      d%q(c) = d%q(c) + 0.1d0 * d%res(c) / d%vol(c)
      d%res(c) = 0.0d0
    end do
  end subroutine

  subroutine host_monitor(d, s)
    type(cell_data_t), intent(in) :: d
    real(8), intent(inout) :: s
    s = s + d%q(1)
  end subroutine

  subroutine host_inlet(d, t)
    type(cell_data_t), intent(inout) :: d
    integer, intent(in) :: t
    d%q(1) = 1.0d0 + 0.01d0 * t
  end subroutine

  subroutine host_dump(d)
    type(cell_data_t), intent(in) :: d
    open(11, file='q.bin', form='unformatted', access='stream')
    write(11) d%q
    close(11)
  end subroutine
end module

program own_app
  use own_mod
  implicit none
  integer, parameter :: nc = 4000, ne = nc - 1
  integer, allocatable :: e2c(:, :)
  real(8), allocatable :: w(:)
  type(cell_data_t) :: d
  real(8) :: s
  integer :: i, t
  allocate(e2c(2, ne), w(ne), d%q(nc), d%res(nc), d%vol(nc))
  do i = 1, ne
    e2c(1, i) = i
    e2c(2, i) = i + 1
    w(i) = 1.0d0 + mod(i, 7)
  end do
  do i = 1, nc
    d%q(i) = sin(0.01d0 * i)
    d%res(i) = 0.0d0
    d%vol(i) = 10.0d0 + mod(i, 3)
  end do
  s = 0.0d0
  do t = 1, 20
    call residual(ne, nc, e2c, w, d)
#ifdef PLANT_BUG
    if (t == 7) d%res(5) = d%res(5) * (1.0d0 + 1.0d-9)
#endif
    call update(nc, d)
    call host_monitor(d, s)
    if (mod(t, 5) == 0) call host_inlet(d, t)
  end do
  call host_dump(d)
  print '(es24.16)', s
end program
