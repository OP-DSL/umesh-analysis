//===- SymbolicExpr.cpp - Symbolic extent & array subscript DAG -----------===//

#include "FUA/Analysis/SymbolicExpr.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace fua {

ExprPtr SymbolicExpr::makeConst(int64_t v) {
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::ConstInt;
  e->constVal = v;
  return e;
}

ExprPtr SymbolicExpr::makeScalar(std::string canonicalKey,
                                 std::string displayName) {
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::ScalarVar;
  e->canonicalKey = std::move(canonicalKey);
  e->name = std::move(displayName);
  return e;
}

ExprPtr SymbolicExpr::makeLoopIV(int loopId, std::string name,
                                 bool isFixedSmall, int64_t lo, int64_t hi) {
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::LoopIV;
  e->loopId = loopId;
  e->name = std::move(name);
  e->isFixedSmallRange = isFixedSmall;
  e->rangeLow = lo;
  e->rangeHigh = hi;
  return e;
}

ExprPtr SymbolicExpr::makeAffine(int64_t scale, ExprPtr base, int64_t offset) {
  if (!base)
    return makeConst(offset);
  if (scale == 0)
    return makeConst(offset);
  if (base->kind == ExprKind::ConstInt)
    return makeConst(scale * base->constVal + offset);
  if (base->kind == ExprKind::Affine) {
    return makeAffine(scale * base->affineScale, base->affineBase,
                      scale * base->affineOffset + offset);
  }
  if (scale == 1 && offset == 0)
    return base;
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::Affine;
  e->affineScale = scale;
  e->affineBase = std::move(base);
  e->affineOffset = offset;
  return e;
}

ExprPtr SymbolicExpr::makeArrayRead(std::string arrayKey, std::string arrayName,
                                    std::vector<ExprPtr> subs) {
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::ArrayRead;
  e->canonicalKey = std::move(arrayKey);
  e->name = std::move(arrayName);
  e->subscripts = std::move(subs);
  return e;
}

ExprPtr SymbolicExpr::makeBinary(BinaryOp op, ExprPtr lhs, ExprPtr rhs) {
  if (op == BinaryOp::Add)
    return add(lhs, rhs);
  if (op == BinaryOp::Sub)
    return sub(lhs, rhs);
  if (op == BinaryOp::Mul)
    return mul(lhs, rhs);
  if (op == BinaryOp::Neg)
    return neg(lhs);
  if (op == BinaryOp::Abs && lhs && lhs->kind == ExprKind::ConstInt)
    return makeConst(std::abs(lhs->constVal));
  if (op == BinaryOp::Mod && lhs && rhs && lhs->kind == ExprKind::ConstInt &&
      rhs->kind == ExprKind::ConstInt && rhs->constVal != 0)
    return makeConst(lhs->constVal % rhs->constVal);
  if (op == BinaryOp::Div && lhs && rhs && lhs->kind == ExprKind::ConstInt &&
      rhs->kind == ExprKind::ConstInt && rhs->constVal != 0)
    return makeConst(lhs->constVal / rhs->constVal);
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::Binary;
  e->binOp = op;
  e->lhs = std::move(lhs);
  e->rhs = std::move(rhs);
  return e;
}

ExprPtr SymbolicExpr::makeUnknown(std::string opFingerprint) {
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::Unknown;
  e->name = std::move(opFingerprint);
  return e;
}

ExprPtr SymbolicExpr::add(ExprPtr a, ExprPtr b) {
  if (!a || !b)
    return makeUnknown("add_null");
  if (a->kind == ExprKind::ConstInt && b->kind == ExprKind::ConstInt)
    return makeConst(a->constVal + b->constVal);
  if (a->kind == ExprKind::ConstInt)
    return makeAffine(1, b, a->constVal);
  if (b->kind == ExprKind::ConstInt)
    return makeAffine(1, a, b->constVal);
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::Binary;
  e->binOp = BinaryOp::Add;
  e->lhs = std::move(a);
  e->rhs = std::move(b);
  return e;
}

ExprPtr SymbolicExpr::sub(ExprPtr a, ExprPtr b) {
  if (!a || !b)
    return makeUnknown("sub_null");
  if (a->kind == ExprKind::ConstInt && b->kind == ExprKind::ConstInt)
    return makeConst(a->constVal - b->constVal);
  if (b->kind == ExprKind::ConstInt)
    return makeAffine(1, a, -b->constVal);
  if (a->kind == ExprKind::ConstInt)
    return makeAffine(-1, b, a->constVal);
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::Binary;
  e->binOp = BinaryOp::Sub;
  e->lhs = std::move(a);
  e->rhs = std::move(b);
  return e;
}

ExprPtr SymbolicExpr::mul(ExprPtr a, ExprPtr b) {
  if (!a || !b)
    return makeUnknown("mul_null");
  if (a->kind == ExprKind::ConstInt && b->kind == ExprKind::ConstInt)
    return makeConst(a->constVal * b->constVal);
  if (a->kind == ExprKind::ConstInt)
    return makeAffine(a->constVal, b, 0);
  if (b->kind == ExprKind::ConstInt)
    return makeAffine(b->constVal, a, 0);
  auto e = std::make_shared<SymbolicExpr>();
  e->kind = ExprKind::Binary;
  e->binOp = BinaryOp::Mul;
  e->lhs = std::move(a);
  e->rhs = std::move(b);
  return e;
}

ExprPtr SymbolicExpr::neg(ExprPtr a) {
  if (!a)
    return makeUnknown("neg_null");
  if (a->kind == ExprKind::ConstInt)
    return makeConst(-a->constVal);
  return makeAffine(-1, a, 0);
}

std::string SymbolicExpr::toString() const {
  std::ostringstream os;
  switch (kind) {
  case ExprKind::ConstInt:
    os << constVal;
    break;
  case ExprKind::ScalarVar:
    os << (name.empty() ? canonicalKey : name);
    break;
  case ExprKind::LoopIV:
    os << name;
    break;
  case ExprKind::Affine:
    if (affineScale == -1)
      os << "-" << affineBase->toString();
    else if (affineScale != 1)
      os << affineScale << "*" << affineBase->toString();
    else
      os << affineBase->toString();
    if (affineOffset > 0)
      os << "+" << affineOffset;
    else if (affineOffset < 0)
      os << affineOffset;
    break;
  case ExprKind::ArrayRead:
    os << (name.empty() ? canonicalKey : name) << "(";
    for (size_t i = 0; i < subscripts.size(); ++i) {
      if (i > 0)
        os << ",";
      os << (subscripts[i] ? subscripts[i]->toString() : "?");
    }
    os << ")";
    break;
  case ExprKind::Binary:
    switch (binOp) {
    case BinaryOp::Neg:
      os << "-(" << (lhs ? lhs->toString() : "?") << ")";
      break;
    case BinaryOp::Abs:
      os << "abs(" << (lhs ? lhs->toString() : "?") << ")";
      break;
    case BinaryOp::Mod:
      os << "mod(" << (lhs ? lhs->toString() : "?") << ","
         << (rhs ? rhs->toString() : "?") << ")";
      break;
    case BinaryOp::Min:
      os << "min(" << (lhs ? lhs->toString() : "?") << ","
         << (rhs ? rhs->toString() : "?") << ")";
      break;
    case BinaryOp::Max:
      os << "max(" << (lhs ? lhs->toString() : "?") << ","
         << (rhs ? rhs->toString() : "?") << ")";
      break;
    default: {
      const char *sym = binOp == BinaryOp::Add   ? "+"
                        : binOp == BinaryOp::Sub ? "-"
                        : binOp == BinaryOp::Mul ? "*"
                                                 : "/";
      os << "(" << (lhs ? lhs->toString() : "?") << sym
         << (rhs ? rhs->toString() : "?") << ")";
      break;
    }
    }
    break;
  case ExprKind::Unknown:
    os << "?<" << name << ">";
    break;
  }
  return os.str();
}

bool SymbolicExpr::equals(const SymbolicExpr &other) const {
  if (kind != other.kind)
    return false;
  switch (kind) {
  case ExprKind::ConstInt:
    return constVal == other.constVal;
  case ExprKind::ScalarVar:
    return canonicalKey == other.canonicalKey;
  case ExprKind::LoopIV:
    return loopId == other.loopId;
  case ExprKind::Affine:
    return affineScale == other.affineScale &&
           affineOffset == other.affineOffset && affineBase &&
           other.affineBase && affineBase->equals(*other.affineBase);
  case ExprKind::ArrayRead:
    if (canonicalKey != other.canonicalKey ||
        subscripts.size() != other.subscripts.size())
      return false;
    for (size_t i = 0; i < subscripts.size(); ++i) {
      if (!subscripts[i] || !other.subscripts[i] ||
          !subscripts[i]->equals(*other.subscripts[i]))
        return false;
    }
    return true;
  case ExprKind::Binary:
    if (binOp != other.binOp)
      return false;
    if ((bool)lhs != (bool)other.lhs || (bool)rhs != (bool)other.rhs)
      return false;
    if (lhs && !lhs->equals(*other.lhs))
      return false;
    if (rhs && !rhs->equals(*other.rhs))
      return false;
    return true;
  case ExprKind::Unknown:
    return name == other.name;
  }
  return false;
}

int SymbolicExpr::indirectionDepth() const {
  switch (kind) {
  case ExprKind::ConstInt:
  case ExprKind::ScalarVar:
  case ExprKind::LoopIV:
  case ExprKind::Unknown:
    return 0;
  case ExprKind::Affine:
    return affineBase ? affineBase->indirectionDepth() : 0;
  case ExprKind::ArrayRead: {
    int maxSub = 0;
    for (const auto &s : subscripts) {
      if (s)
        maxSub = std::max(maxSub, s->indirectionDepth());
    }
    return 1 + maxSub;
  }
  case ExprKind::Binary: {
    int l = lhs ? lhs->indirectionDepth() : 0;
    int r = rhs ? rhs->indirectionDepth() : 0;
    return std::max(l, r);
  }
  }
  return 0;
}

void SymbolicExpr::collectArrayReadChain(std::vector<ArrayReadRef> &out) const {
  switch (kind) {
  case ExprKind::Affine:
    if (affineBase)
      affineBase->collectArrayReadChain(out);
    break;
  case ExprKind::ArrayRead:
    for (const auto &s : subscripts) {
      if (s)
        s->collectArrayReadChain(out);
    }
    out.push_back(ArrayReadRef{canonicalKey, name, this});
    break;
  case ExprKind::Binary:
    if (lhs)
      lhs->collectArrayReadChain(out);
    if (rhs)
      rhs->collectArrayReadChain(out);
    break;
  default:
    break;
  }
}

bool SymbolicExpr::dependsOnLoopIV(int targetLoopId) const {
  switch (kind) {
  case ExprKind::LoopIV:
    return loopId == targetLoopId;
  case ExprKind::Affine:
    return affineBase && affineBase->dependsOnLoopIV(targetLoopId);
  case ExprKind::ArrayRead:
    for (const auto &s : subscripts)
      if (s && s->dependsOnLoopIV(targetLoopId))
        return true;
    return false;
  case ExprKind::Binary:
    return (lhs && lhs->dependsOnLoopIV(targetLoopId)) ||
           (rhs && rhs->dependsOnLoopIV(targetLoopId));
  default:
    return false;
  }
}

bool SymbolicExpr::containsUnknown() const {
  switch (kind) {
  case ExprKind::Unknown:
    return true;
  case ExprKind::Affine:
    return affineBase && affineBase->containsUnknown();
  case ExprKind::ArrayRead:
    for (const auto &s : subscripts)
      if (s && s->containsUnknown())
        return true;
    return false;
  case ExprKind::Binary:
    return (lhs && lhs->containsUnknown()) || (rhs && rhs->containsUnknown());
  default:
    return false;
  }
}

std::optional<std::pair<int64_t, int64_t>>
SymbolicExpr::extractAffineInIV(int targetLoopId) const {
  if (kind == ExprKind::LoopIV && loopId == targetLoopId)
    return std::make_pair(int64_t{1}, int64_t{0});
  if (kind == ExprKind::Affine && affineBase &&
      affineBase->kind == ExprKind::LoopIV &&
      affineBase->loopId == targetLoopId) {
    return std::make_pair(affineScale, affineOffset);
  }
  return std::nullopt;
}

bool SymbolicExpr::isConstantOrFixedSmall() const {
  switch (kind) {
  case ExprKind::ConstInt:
    return true;
  case ExprKind::LoopIV:
    return isFixedSmallRange;
  case ExprKind::Affine:
    return affineBase && affineBase->isConstantOrFixedSmall();
  case ExprKind::Binary:
    return (!lhs || lhs->isConstantOrFixedSmall()) &&
           (!rhs || rhs->isConstantOrFixedSmall());
  default:
    return false;
  }
}

} // namespace fua
