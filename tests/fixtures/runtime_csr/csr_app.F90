! Fixture for run_runtime_csr.py: 1D chain of cells stored as a CSR graph.
#define Cells_Range(n) 1, n
module secret_csr_mod
  implicit none
contains
  subroutine secret_spmv(n, row, col, val, x, y)
    integer, intent(in) :: n, row(:), col(:)
    real(8), intent(in) :: val(:), x(:)
    real(8), intent(inout) :: y(:)
    integer :: i, j
    real(8) :: s
    do i = 1, n
      s = 0.0d0
      do j = row(i), row(i+1) - 1
        s = s + val(j) * x(col(j))
      end do
      y(i) = s
    end do
  end subroutine

  subroutine secret_spmv_unsym(n, row, col, wal, x, y)
    integer, intent(in) :: n, row(:), col(:)
    real(8), intent(in) :: wal(:), x(:)
    real(8), intent(inout) :: y(:)
    integer :: i, j
    real(8) :: s
    do i = 1, n
      s = 0.0d0
      do j = row(i), row(i+1) - 1
        s = s + wal(j) * x(col(j))
      end do
      y(i) = s
    end do
  end subroutine

  subroutine secret_macro(n, x, y, skip)
    integer, intent(in) :: n
    real(8), intent(inout) :: x(:)
    real(8), intent(in) :: y(:)
    logical, intent(in) :: skip
    integer :: c
    if (skip) return
    do c = Cells_Range(n)
      x(c) = 0.5d0 * x(c) + 0.25d0 * y(c)
    end do
  end subroutine
end module

program secret_app
  use secret_csr_mod
  implicit none
  integer, parameter :: n = 2000
  integer, allocatable :: row(:), col(:)
  real(8), allocatable :: val(:), wal(:), x(:), y(:)
  integer :: i, k, it
  allocate(row(n+1), col(3*n), val(3*n), wal(3*n), x(n), y(n))
  k = 1
  do i = 1, n
    row(i) = k
    if (i > 1) then
      col(k) = i - 1; val(k) = -1.0d0; wal(k) = -1.5d0; k = k + 1
    end if
    col(k) = i; val(k) = 2.0d0; wal(k) = 2.0d0; k = k + 1
    if (i < n) then
      col(k) = i + 1; val(k) = -1.0d0; wal(k) = -0.5d0; k = k + 1
    end if
  end do
  row(n+1) = k
  x(:) = 1.0d0
  y(:) = 0.0d0
  do it = 1, 300
    call secret_spmv(n, row, col, val, x, y)
    call secret_spmv_unsym(n, row, col, wal, x, y)
    call secret_macro(n, x, y, mod(it, 2) == 0)
  end do
  print '(es24.16)', sum(x)
end program
