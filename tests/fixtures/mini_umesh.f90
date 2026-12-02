! Minimal synthetic unstructured-mesh Fortran fixture for end-to-end CI smoke tests
! (exercises Flang HLFIR extraction, external module auto-stubbing, OP2 conformant
! direct + indirect kernels, non-OP2 double indirection, and zero-leak redaction).
module proprietary_smoke_mod
  use nonexistent_vendor_mpi_mod
  implicit none
contains

  subroutine proprietary_direct_kernel(nel, el_density, el_pressure)
    integer, intent(in) :: nel
    real(8), intent(in) :: el_density(nel)
    real(8), intent(out) :: el_pressure(nel)
    integer :: iel
    do iel = 1, nel
      el_pressure(iel) = 1.4d0 * el_density(iel)
    end do
  end subroutine proprietary_direct_kernel

  subroutine proprietary_scatter_kernel(nel, nnd, cell_to_node, cell_force, node_force)
    integer, intent(in) :: nel, nnd
    integer, intent(in) :: cell_to_node(4, nel)
    real(8), intent(in) :: cell_force(4, nel)
    real(8), intent(inout) :: node_force(nnd)
    integer :: iel, k, ind
    do iel = 1, nel
      do k = 1, 4
        ind = cell_to_node(k, iel)
        node_force(ind) = node_force(ind) + cell_force(k, iel)
      end do
    end do
  end subroutine proprietary_scatter_kernel

  subroutine proprietary_double_indirection(nel, map_a, map_b, field_x)
    integer, intent(in) :: nel
    integer, intent(in) :: map_a(nel), map_b(nel)
    real(8), intent(inout) :: field_x(nel)
    integer :: iel, j1, j2
    do iel = 1, nel
      j1 = map_a(iel)
      j2 = map_b(j1)
      field_x(iel) = field_x(j2)
    end do
  end subroutine proprietary_double_indirection

end module proprietary_smoke_mod
