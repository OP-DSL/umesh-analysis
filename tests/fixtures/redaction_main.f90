! Names that are only reachable through the main program and its internal
! procedures. Every loop below must end up in an anonymized reproducer.
program turbosecret
  implicit none
  integer, parameter :: n = 100
  integer :: e2n(2, n), i
  real(8) :: x(n + 1)
  do i = 1, n
    e2n(1, i) = i
    e2n(2, i) = i + 1
  end do
  x = 1.0d0
  call innersecret()
  do i = 1, n
    if (x(e2n(1, i)) > 1.0d9) goto 98
    x(e2n(2, i)) = x(e2n(2, i)) + x(e2n(1, i))
  end do
98 print *, x(1)
contains
  subroutine innersecret()
    integer :: k
    do k = 1, n
      x(e2n(2, k)) = x(e2n(2, k)) - x(e2n(1, k))
      write (11, *) x(e2n(1, k))
    end do
  end subroutine
end program
