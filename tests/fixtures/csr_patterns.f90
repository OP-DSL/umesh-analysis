! Fixture for run_loop_patterns.py. Comments on a DO line state what the
! analyzer must report for it:
!   expect: <classification> <nest role> [<diagnostic code> ...]
!   csr:    <kind> <verdict>
!   unmatched: <why the row loop was not analysed>
module csrm
  implicit none
  type mat
    integer, pointer :: row(:), col(:), dia(:)
    real(8), pointer :: val(:)
  end type
contains
subroutine spmv(n,A,x,y)
  integer,intent(in)::n; type(mat),intent(in)::A; real(8)::x(n),y(n); integer::i,j,k
  do i=1,n  ! csr: gather edge_loop_same_flops
    y(i)=0.d0
    do j=A%row(i),A%row(i+1)-1
      k=A%col(j)
      y(i)=y(i)+A%val(j)*x(k)
    end do
  end do
end subroutine
subroutine flux(n,row,col,g,x,r)   ! antisymmetric pair flux: halves
  integer,intent(in)::n,row(:),col(:); real(8)::g(:),x(3,n),r(n); integer::i,j,k; real(8)::f,s
  do i=1,n  ! csr: gather edge_loop_saves_flops
    s=0.d0
    do j=row(i),row(i+1)-1
      k=col(j)
      f=g(j)*(x(1,k)-x(1,i))*(x(2,k)+x(2,i))/sqrt((x(1,k)-x(1,i))**2+(x(3,k)-x(3,i))**2)
      s=s+f
    end do
    r(i)=s*0.5d0
  end do
end subroutine
subroutine upwind(n,row,col,g,x,r) ! not symmetric: no saving
  integer,intent(in)::n,row(:),col(:); real(8)::g(:),x(n),r(n); integer::i,j,k
  do i=1,n  ! csr: gather edge_loop_same_flops
    do j=row(i),row(i+1)-1
      k=col(j)
      r(i)=r(i)-g(j)*x(k)*x(k)*exp(x(k)-2.d0*x(i))
    end do
  end do
end subroutine
subroutine gs(n,row,col,a,d,x,b)   ! recurrence
  integer,intent(in)::n,row(:),col(:); real(8)::a(:),d(:),x(n),b(n); integer::i,j,k; real(8)::s
  do i=1,n  ! csr: recurrence keep_in_solver
    s=b(i)
    do j=row(i),row(i+1)-1
      k=col(j)
      if(k/=i) s=s-a(j)*x(k)
    end do
    x(i)=s*d(i)
  end do
end subroutine
subroutine half(n,row,col,g,x,r)   ! already an edge loop in CSR clothing
  integer,intent(in)::n,row(:),col(:); real(8)::g(:),x(n),r(n); integer::i,j,k; real(8)::f
  do i=1,n  ! csr: pair_scatter already_edge_loop
    do j=row(i),row(i+1)-1
      k=col(j)
      if(k>i) then
        f=g(j)*(x(k)-x(i))
        r(i)=r(i)+f
        r(k)=r(k)-f
      end if
    end do
  end do
end subroutine
subroutine c2f(n,nf,cf,fc,g,x,r)   ! cell -> faces -> other cell
  integer,intent(in)::n,nf(:),cf(:,:),fc(:,:); real(8)::g(:),x(n),r(n); integer::c,i,s,c1,c2
  do c=1,n  ! csr: gather edge_loop_saves_flops
    do i=1,nf(c)
      s=cf(i,c); c1=fc(1,s); c2=fc(2,s)
      if(c==c1) then
        r(c)=r(c)+g(s)*(x(c2)-x(c1))
      else
        r(c)=r(c)-g(s)*(x(c2)-x(c1))
      end if
    end do
  end do
end subroutine
subroutine blk(n,row,col,a,x,y)   ! 5x5 block spmv
  integer,intent(in)::n,row(:),col(:); real(8)::a(5,5,*),x(5,n),y(5,n); integer::i,j,k,p,q
  do i=1,n  ! csr: gather edge_loop_same_flops
    do p=1,5; y(p,i)=0.d0; end do
    do j=row(i),row(i+1)-1
      k=col(j)
      do q=1,5
        do p=1,5
          y(p,i)=y(p,i)+a(p,q,j)*x(q,k)
        end do
      end do
    end do
  end do
end subroutine
subroutine maxnb(n,row,col,x,xm)
  integer,intent(in)::n,row(:),col(:); real(8)::x(n),xm(n); integer::i,j
  do i=1,n  ! csr: gather_extremum edge_loop_same_flops
    xm(i)=x(i)
    do j=row(i),row(i+1)-1
      xm(i)=max(xm(i),x(col(j)))
    end do
  end do
end subroutine
subroutine asm(n,row,col,x,a)   ! writes nnz values directly
  integer,intent(in)::n,row(:),col(:); real(8)::x(n),a(:); integer::i,j
  do i=1,n  ! csr: entry_update entry_loop
    do j=row(i),row(i+1)-1
      a(j)=x(i)*x(col(j))
    end do
  end do
end subroutine
subroutine renumbered(n,perm,row,col,a,x,y)
  integer,intent(in)::n,perm(:),row(:),col(:); real(8)::a(:),x(n),y(n); integer::ii,i,j
  do ii=1,n  ! unmatched: row number is itself read from an array
    i=perm(ii)
    do j=row(i),row(i+1)-1
      y(i)=y(i)+a(j)*x(col(j))
    end do
  end do
end subroutine
subroutine running(n,cnt,a,y)
  integer,intent(in)::n,cnt(:); real(8)::a(:),y(n); integer::i,j,off
  off=0
  do i=1,n  ! unmatched: bound combines an array element with other values
    do j=off+1,off+cnt(i)
      y(i)=y(i)+a(j)
    end do
    off=off+cnt(i)
  end do
end subroutine
subroutine components(n,row,col,a,x,y)
  integer,intent(in)::n,row(:),col(:); real(8)::a(:),x(3,n),y(3,n); integer::i,j,d
  do i=1,n  ! unmatched: another loop lies between the row loop and the entry loop
    do d=1,3
      do j=row(i),row(i+1)-1
        y(d,i)=y(d,i)+a(j)*x(d,col(j))
      end do
    end do
  end do
end subroutine
end module
