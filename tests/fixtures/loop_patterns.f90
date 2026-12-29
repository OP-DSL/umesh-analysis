! Fixture for run_loop_patterns.py. Comments on a DO line state what the
! analyzer must report for it:
!   expect: <classification> <nest role> [<diagnostic code> ...]
!   csr:    <kind> <verdict>
module m
contains
subroutine s1(nf,nc,f2c,x,flux,cross,res,dq,geo)
 integer, intent(in) :: nf,nc,f2c(2,nf)
 real(8) :: x(nc),flux(nf),cross(nc),res(5,nc),dq(5,nf),geo(nf)
 integer :: s,c1,c2,k
 real(8) :: fex, fim, t(5)
 do s=1,nf  ! expect: op2_conformant primary
  c1=f2c(1,s); c2=f2c(2,s)
  fex=x(c1)-x(c2); fim=geo(s)*fex
  cross(c1) = cross(c1) + fex - fim
  if (c2>0) cross(c2) = cross(c2) - fex + fim
  res(:,c1) = res(:,c1) + dq(:,s)*geo(s)
  res(1:5,c2) = res(1:5,c2) - dq(1:5,s)*geo(s) + t
 end do
 ! gauss-seidel like: NOT an increment
 do s=1,nf  ! expect: non_op2 primary E_INDIRECT_RW_CONFLICT
  c1=f2c(1,s); c2=f2c(2,s)
  x(c1) = x(c1) + geo(s)*x(c2)
 end do
 do s=1,nf  ! expect: op2_conformant primary
  c1=f2c(1,s)
  if (c1 == 3) cycle
  x(c1) = x(c1) + geo(s)
 end do
 do k=1,3  ! expect: non_mesh container
  do s=1,nf  ! expect: op2_conformant nested_primary
   c1=f2c(1,s)
   if (geo(s) < 0) cycle
   x(c1) = x(c1) + geo(s)
  end do
  do c1=1,nc  ! expect: op2_conformant nested_primary
   cross(c1)=x(c1)*k
  end do
 end do
end subroutine
end module
module nn
 type reg_t
  integer, allocatable :: f_face(:), l_face(:), typ(:)
 end type
contains
subroutine addto(a,b)
 real(8), intent(inout) :: a
 real(8), intent(in) :: b
 a = a + b
end subroutine
subroutine flux5(q,r)
 real(8), intent(in) :: q(5)
 real(8), intent(inout) :: r(5)
 integer :: k
 do k=1,5
  r(k) = r(k) - q(k)*2
 end do
end subroutine
subroutine s2(nf,nc,nrk,nsc,f2c,ia,ja,a,x,y,q,r,phi,reg,nreg,w,alpha,tot,nn2c,cnode,vol,lst)
 integer :: nf,nc,nrk,nsc,nreg,f2c(2,nf),ia(nc+1),ja(*),nn2c(nc),cnode(8,nc),lst(nc)
 real(8) :: a(*),x(nc),y(nc),q(5,nc),r(5,nc),phi(nc,nsc),w(3,nc),alpha(nrk),tot,vol(nc)
 type(reg_t) :: reg
 integer :: i,k,rk,s,c1,c2,ir,sc,c,cnt
 real(8) :: sm, res
 do rk=1,nrk  ! expect: non_mesh container
  do s=1,nf  ! expect: op2_conformant nested_primary
   call flux5(q(:,f2c(1,s)), r(:,f2c(2,s)))
   call addto(y(f2c(1,s)), alpha(rk))
  end do
  do c=1,nc  ! expect: op2_conformant nested_primary
   q(:,c) = q(:,c) + alpha(rk)*r(:,c)
  end do
  r(:,:) = 0
 end do
 do ir=1,nreg  ! expect: non_mesh container
  if (reg%typ(ir)==1) then
   do s=reg%f_face(ir),reg%l_face(ir)  ! expect: op2_conformant nested_primary
    c1=f2c(1,s)
    y(c1)=y(c1)+x(c1)
   end do
  end if
 end do
 do i=1,nc  ! expect: non_op2 primary E_VARIABLE_ARITY_CSR
  sm=0
  do k=ia(i),ia(i+1)-1
   sm=sm+a(k)*x(ja(k))
  end do
  y(i)=sm
 end do
 do i=1,nc  ! expect: non_op2 primary E_VARIABLE_ARITY_CSR E_INDIRECT_RW_CONFLICT
  sm=0
  do k=ia(i),ia(i+1)-1
   sm=sm-a(k)*x(ja(k))
  end do
  x(i)=x(i)+sm
 end do
 do sc=1,nsc  ! expect: underdefined primary W_AMBIGUOUS_LOOP_NEST E_UNDERDEFINED_LOOP_BOUND
  do c=1,nc  ! expect: op2_conformant ambiguous_inner
   phi(c,sc)=0
  end do
 end do
 tot=0; cnt=0
 do c=1,nc  ! expect: op2_conformant primary
  tot = tot + dot_product(w(:,c),w(:,c)) - x(c)
  cnt = cnt + 1
 end do
 cnt=0
 do c=1,nc  ! expect: non_op2 primary E_LOOP_CARRIED_DEP
  if (x(c)>0) then
   cnt=cnt+1
   lst(cnt)=c
  end if
 end do
 do c=1,nc  ! expect: non_op2 primary E_VARIABLE_ARITY_CSR
  vol(c)=0
  do k=1,nn2c(c)
   vol(c)=vol(c)+x(cnode(k,c))
  end do
 end do
 do                                ! convergence loop container (cfg)
  res=0
  do c=1,nc  ! expect: op2_conformant primary
   res=max(res,abs(x(c)-y(c)),0.5d0)
  end do
  if (res<1e-3) exit
 end do
end subroutine
end module
module guarded_extremum
contains
subroutine cell_max(nf,nc,f2c,x,xmax,tmax)
  integer, intent(in) :: nf,nc,f2c(2,nf)
  real(8) :: x(nf),xmax(nc),tmax(nc)
  integer :: s,c
  do s=1,nf  ! expect: op2_conformant primary
    c=f2c(1,s)
    if (x(s) > tmax(c)) tmax(c) = x(s)
    xmax(c)=max(xmax(c),x(s),0.d0)
  end do
end subroutine
end module
