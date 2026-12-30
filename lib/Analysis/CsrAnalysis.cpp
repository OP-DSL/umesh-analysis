//===- CsrAnalysis.cpp - Row loops over neighbours ------------------------===//

#include "FUA/Analysis/CsrAnalysis.h"
#include "FUA/Analysis/UpdatePattern.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Math/IR/Math.h"
#include "llvm/ADT/Hashing.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace fua {

namespace {

constexpr double kEntityI = 1001, kEntityK = 2002;
constexpr double kEntryIK = 5005, kEntryKI = 6006, kEdge = 7007;
constexpr int kTrials = 8;
constexpr int kMaxOps = 200000;
constexpr int64_t kMaxInnerTrip = 64;

mlir::Value stripConvert(mlir::Value v) {
  while (v)
    if (auto c = v.getDefiningOp<fir::ConvertOp>())
      v = c.getValue();
    else if (auto n = v.getDefiningOp<hlfir::NoReassocOp>())
      v = n.getVal();
    else
      break;
  return v;
}

// `A%val(...)`: the variable and component path, without subscripts.
struct PathInfo {
  std::string key;
  std::string expr; // empty if a subscripted component is involved
  bool ok = false;
};

PathInfo describePath(mlir::Value v, const FunctionInventory &inv,
                      int depth = 0) {
  PathInfo out;
  if (!v || depth > 32)
    return out;
  v = stripConvert(v);
  if (auto ld = v.getDefiningOp<fir::LoadOp>())
    return describePath(ld.getMemref(), inv, depth + 1);
  if (auto ba = v.getDefiningOp<fir::BoxAddrOp>())
    return describePath(ba.getVal(), inv, depth + 1);
  if (auto rb = v.getDefiningOp<fir::ReboxOp>())
    return describePath(rb.getBox(), inv, depth + 1);
  if (auto des = v.getDefiningOp<hlfir::DesignateOp>()) {
    out = describePath(des.getMemref(), inv, depth + 1);
    if (!out.ok)
      return out;
    if (auto comp = des.getComponent()) {
      out.key += "%" + comp->str();
      if (!out.expr.empty())
        out.expr += "%" + comp->str();
    } else if (!des.getIndices().empty()) {
      out.expr.clear(); // element of an array of structures
    }
    return out;
  }
  if (const DeclaredVarInfo *var = inv.lookupVar(v)) {
    out.key = var->canonicalKey;
    out.expr = var->shortName;
    out.ok = true;
    // `a_row => A % row`: identify the array by what the pointer refers to.
    if (var->isPointer) {
      mlir::Value target = inv.resolveLocalPointer(v);
      if (target && stripConvert(target) != v) {
        PathInfo t = describePath(target, inv, depth + 1);
        if (t.ok)
          out.key = t.key;
      }
    }
  }
  return out;
}

// Name of the array itself: "a%val" -> "val".
std::string leafName(const FunctionInventory &inv, llvm::StringRef key) {
  size_t p = key.rfind('%');
  if (p != llvm::StringRef::npos)
    return key.drop_front(p + 1).str();
  for (const DeclaredVarInfo &v : inv.vars)
    if (v.canonicalKey == key)
      return v.shortName;
  return extractShortVarName(key);
}

mlir::Value findIVSlot(fir::DoLoopOp loop) {
  for (mlir::Operation &op : *loop.getBody()) {
    auto st = llvm::dyn_cast<fir::StoreOp>(&op);
    if (!st)
      continue;
    mlir::Value v = stripConvert(st.getValue());
    if (llvm::isa<mlir::BlockArgument>(v) &&
        v.getParentBlock() == loop.getBody())
      return st.getMemref();
  }
  return {};
}

const void *slotKey(mlir::Value mem) {
  mem = stripConvert(mem);
  return mem ? static_cast<const void *>(mem.getDefiningOp()
                                             ? mem.getDefiningOp()
                                             : mem.getAsOpaquePointer())
             : nullptr;
}

// If `v` is a scalar variable assigned earlier in the loop body, its value.
mlir::Value resolveScalar(mlir::Value v, fir::DoLoopOp outer,
                          mlir::Operation *before) {
  v = stripConvert(v);
  auto ld = v ? v.getDefiningOp<fir::LoadOp>() : fir::LoadOp();
  if (!ld || !stripConvert(ld.getMemref()).getDefiningOp<hlfir::DeclareOp>())
    return v;
  const void *key = slotKey(ld.getMemref());
  mlir::Value found;
  for (mlir::Operation &op : *outer.getBody()) {
    if (&op == before)
      break;
    if (auto as = llvm::dyn_cast<hlfir::AssignOp>(&op)) {
      if (slotKey(as.getLhs()) == key)
        found = as.getRhs();
    }
  }
  return found ? stripConvert(found) : v;
}

struct RowBound {
  PathInfo array;
  int64_t rowShift = 0;   // row(i + rowShift)
  int64_t valueShift = 0; // row(...) + valueShift
  bool ok = false;
};

// Match `row(i + s) + d`.
RowBound matchRowBound(mlir::Value v, fir::DoLoopOp outer, mlir::Value ivSlot,
                       mlir::Operation *before, const FunctionInventory &inv) {
  RowBound rb;
  auto peelConst = [&](mlir::Value x, int64_t &shift) {
    x = stripConvert(x);
    for (int guard = 0; guard < 8; ++guard) {
      mlir::Operation *d = x ? x.getDefiningOp() : nullptr;
      if (d && llvm::isa<mlir::arith::AddIOp, mlir::arith::SubIOp>(d)) {
        bool sub = llvm::isa<mlir::arith::SubIOp>(d);
        if (auto c = tryEvalConstInt(d->getOperand(1))) {
          shift += sub ? -*c : *c;
          x = stripConvert(d->getOperand(0));
          continue;
        }
        if (auto c = tryEvalConstInt(d->getOperand(0)); c && !sub) {
          shift += *c;
          x = stripConvert(d->getOperand(1));
          continue;
        }
      }
      break;
    }
    return x;
  };
  v = resolveScalar(peelConst(v, rb.valueShift), outer, before);
  v = peelConst(v, rb.valueShift);
  auto ld = v ? v.getDefiningOp<fir::LoadOp>() : fir::LoadOp();
  auto des = ld ? stripConvert(ld.getMemref()).getDefiningOp<hlfir::DesignateOp>()
                : hlfir::DesignateOp();
  if (!des || des.getIndices().empty())
    return rb;
  bool usesIV = false;
  for (mlir::Value idx : des.getIndices()) {
    int64_t shift = 0;
    mlir::Value i = peelConst(idx, shift);
    auto il = i ? i.getDefiningOp<fir::LoadOp>() : fir::LoadOp();
    if (il && slotKey(il.getMemref()) == slotKey(ivSlot)) {
      usesIV = true;
      rb.rowShift = shift;
    }
  }
  if (!usesIV)
    return rb;
  rb.array = describePath(des.getComponent() ? des.getResult()
                                             : des.getMemref(),
                          inv);
  rb.ok = rb.array.ok;
  return rb;
}

//===----------------------------------------------------------------------===//
// Numeric interpretation of the inner body
//===----------------------------------------------------------------------===//

double hashToDouble(uint64_t h) {
  // splitmix64: a fixed function, so results do not vary between runs.
  h += 0x9e3779b97f4a7c15ULL;
  h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
  h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
  h ^= h >> 31;
  double u = static_cast<double>(h >> 11) * 0x1.0p-53;
  return (h & 1 ? 1.0 : -1.0) * (0.5 + 1.5 * u);
}

uint64_t mix(uint64_t a, uint64_t b) {
  uint64_t h = a ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2));
  return h * 0xff51afd7ed558ccdULL ^ (h >> 33);
}

uint64_t hashString(llvm::StringRef s) {
  uint64_t h = 1469598103934665603ULL;
  for (char c : s)
    h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
  return h;
}

struct Val {
  double d = 0;
  uint64_t addr = 0; // for references and boxes
  std::string base;  // path of the addressed array
  std::string expr;
  bool atI = false, atK = false, atEntry = false; // subscripts used
};

struct Orientation {
  double i, k, entry;
  bool swapped;
};

struct WriteRecord {
  std::string base;
  uint64_t addr;
  bool scalar, atI, atK, atEntry;
  double delta;
  mlir::op2map::AccessMode mode;
};

struct EvalResult {
  bool ok = true;
  std::string why;
  std::vector<double> flopValues;
  std::vector<WriteRecord> writes; // final effect per location
  std::set<std::string> readAtI, readAtK, readAtEntry, colArrays;
  std::map<std::string, std::pair<std::string, int>> entryArrays;
  std::string colName, colExpr;
  bool orderGuard = false, selfGuard = false;
  bool edgeIds = false;
};

class BodyInterpreter {
public:
  BodyInterpreter(const FunctionInventory &inv, fir::DoLoopOp outer,
                  fir::DoLoopOp inner, mlir::Value outerSlot, mlir::Value innerSlot, uint64_t seed,
                  Orientation o, bool edgeIds,
                  const std::map<std::string, int> *entrySigns)
      : inv_(inv), outer_(outer), inner_(inner), outerSlot_(outerSlot), innerSlot_(innerSlot),
        seed_(seed), o_(o), edgeIds_(edgeIds), entrySigns_(entrySigns) {}

  EvalResult run() {
    bindSlot(outerSlot_, o_.i);
    runPrologue();
    bindSlot(innerSlot_, o_.entry);
    execBlock(*inner_.getBody(), /*top=*/true);
    for (auto &[addr, w] : writes_) {
      WriteRecord r = w;
      r.delta = env_[addr] - r.delta;
      res_.writes.push_back(r);
    }
    return std::move(res_);
  }

private:
  // Statements of the row before the inner loop, e.g. `xi = x(i)`. Scalars
  // they set differ from row to row. Whatever cannot be interpreted is given
  // an unrelated value per row.
  void runPrologue() {
    inPrologue_ = true;
    mlir::Block *b = outer_.getBody();
    for (mlir::Operation &op : *b) {
      if (&op == inner_.getOperation())
        break;
      if (op.isAncestor(inner_))
        break;
      execOp(op, true);
      if (res_.ok)
        continue;
      res_.ok = true;
      res_.why.clear();
      walkOpsIterative<hlfir::AssignOp>(&op, [&](hlfir::AssignOp as) {
        if (stripConvert(as.getLhs()).getDefiningOp<hlfir::DeclareOp>()) {
          uint64_t addr = eval(as.getLhs()).addr;
          env_[addr] = rowValue(addr);
        }
      });
      res_.ok = true;
    }
    inPrologue_ = false;
    writes_.clear();
    res_ = EvalResult{};
  }

  // Start value of an accumulator: unrelated between the two rows.
  double rowValue(uint64_t addr) {
    return hashToDouble(
        mix(mix(addr, seed_), static_cast<uint64_t>(o_.i)));
  }

  void fail(llvm::StringRef why) {
    if (res_.ok) {
      res_.ok = false;
      res_.why = why.str();
    }
  }

  void bindSlot(mlir::Value slot, double v) {
    if (!slot)
      return;
    Val a = eval(slot);
    env_[a.addr] = v;
  }

  static int bytesOf(mlir::Type t) {
    return t.isIntOrFloat() ? (t.getIntOrFloatBitWidth() + 7) / 8 : 8;
  }

  Val eval(mlir::Value v) {
    if (auto it = vals_.find(v.getAsOpaquePointer()); it != vals_.end())
      return it->second;
    Val r;
    mlir::Operation *d = v.getDefiningOp();
    if (d) {
      r = evalOp(d, v);
    } else {
      r.addr = mix(hashString("arg"), llvm::cast<mlir::BlockArgument>(v)
                                          .getArgNumber());
      r.d = hashToDouble(mix(seed_, r.addr));
    }
    vals_[v.getAsOpaquePointer()] = r;
    return r;
  }

  double flop(double x) {
    res_.flopValues.push_back(x);
    return x;
  }

  Val evalOp(mlir::Operation *d, mlir::Value v) {
    Val r;
    if (++ops_ > kMaxOps) {
      fail("body too large");
      return r;
    }
    if (auto c = llvm::dyn_cast<mlir::arith::ConstantOp>(d)) {
      if (auto i = llvm::dyn_cast<mlir::IntegerAttr>(c.getValue()))
        r.d = static_cast<double>(i.getValue().getSExtValue());
      else if (auto f = llvm::dyn_cast<mlir::FloatAttr>(c.getValue()))
        r.d = f.getValue().convertToDouble();
      return r;
    }
    if (auto dec = llvm::dyn_cast<hlfir::DeclareOp>(d)) {
      PathInfo p = describePath(v, inv_);
      r.base = p.ok ? p.key : dec.getUniqName().str();
      r.expr = p.expr;
      r.addr = hashString(r.base);
      return r;
    }
    if (llvm::isa<fir::ConvertOp, hlfir::NoReassocOp, fir::BoxAddrOp,
                  fir::ReboxOp, fir::EmboxOp>(d)) {
      Val in = eval(d->getOperand(0));
      if (llvm::isa<fir::ConvertOp>(d) && v.getType().isIntOrIndex() &&
          llvm::isa<mlir::FloatType>(d->getOperand(0).getType()))
        in.d = std::trunc(in.d);
      return in;
    }
    if (auto des = llvm::dyn_cast<hlfir::DesignateOp>(d))
      return evalDesignate(des);
    if (auto ld = llvm::dyn_cast<fir::LoadOp>(d))
      return evalLoad(ld);

    auto num = [&](unsigned i) { return eval(d->getOperand(i)).d; };
    using namespace mlir;
    if (llvm::isa<arith::AddFOp>(d)) { r.d = flop(num(0) + num(1)); return r; }
    if (llvm::isa<arith::SubFOp>(d)) { r.d = flop(num(0) - num(1)); return r; }
    if (llvm::isa<arith::MulFOp>(d)) { r.d = flop(num(0) * num(1)); return r; }
    if (llvm::isa<arith::DivFOp>(d)) { r.d = flop(num(0) / num(1)); return r; }
    if (llvm::isa<arith::NegFOp>(d)) { r.d = -num(0); return r; }
    if (llvm::isa<arith::MaximumFOp, arith::MaxNumFOp>(d)) {
      r.d = flop(std::max(num(0), num(1))); return r;
    }
    if (llvm::isa<arith::MinimumFOp, arith::MinNumFOp>(d)) {
      r.d = flop(std::min(num(0), num(1))); return r;
    }
    if (llvm::isa<arith::AddIOp>(d)) { r.d = num(0) + num(1); return r; }
    if (llvm::isa<arith::SubIOp>(d)) { r.d = num(0) - num(1); return r; }
    if (llvm::isa<arith::MulIOp>(d)) { r.d = num(0) * num(1); return r; }
    if (llvm::isa<arith::MaxSIOp>(d)) { r.d = std::max(num(0), num(1)); return r; }
    if (llvm::isa<arith::MinSIOp>(d)) { r.d = std::min(num(0), num(1)); return r; }
    if (llvm::isa<arith::DivSIOp>(d)) {
      double b = num(1); r.d = b == 0 ? 0 : std::trunc(num(0) / b); return r;
    }
    if (llvm::isa<arith::RemSIOp>(d)) {
      double b = num(1); r.d = b == 0 ? 0 : std::fmod(num(0), b); return r;
    }
    if (llvm::isa<arith::AndIOp>(d)) { r.d = num(0) != 0 && num(1) != 0; return r; }
    if (llvm::isa<arith::OrIOp>(d)) { r.d = num(0) != 0 || num(1) != 0; return r; }
    if (llvm::isa<arith::XOrIOp>(d)) { r.d = (num(0) != 0) != (num(1) != 0); return r; }
    if (llvm::isa<arith::ExtSIOp, arith::ExtUIOp, arith::TruncIOp,
                  arith::IndexCastOp, arith::SIToFPOp, arith::ExtFOp,
                  arith::TruncFOp>(d)) { r.d = num(0); return r; }
    if (auto s = llvm::dyn_cast<arith::SelectOp>(d)) {
      return eval(s.getCondition()).d != 0 ? eval(s.getTrueValue())
                                           : eval(s.getFalseValue());
    }
    if (auto c = llvm::dyn_cast<arith::CmpFOp>(d)) {
      double a = num(0), b = num(1);
      using P = arith::CmpFPredicate;
      switch (c.getPredicate()) {
      case P::OEQ: case P::UEQ: r.d = a == b; break;
      case P::ONE: case P::UNE: r.d = a != b; break;
      case P::OLT: case P::ULT: r.d = a < b; break;
      case P::OLE: case P::ULE: r.d = a <= b; break;
      case P::OGT: case P::UGT: r.d = a > b; break;
      case P::OGE: case P::UGE: r.d = a >= b; break;
      default: r.d = 1; break;
      }
      return r;
    }
    if (auto c = llvm::dyn_cast<arith::CmpIOp>(d)) {
      double a = num(0), b = num(1);
      bool pairTest = !edgeIds_ && ((a == o_.i && b == o_.k) ||
                                    (a == o_.k && b == o_.i));
      using P = arith::CmpIPredicate;
      bool equality = c.getPredicate() == P::eq || c.getPredicate() == P::ne;
      if (!edgeIds_ && (suspectEdge_.count(a) || suspectEdge_.count(b)) &&
          (a == o_.i || b == o_.i))
        res_.edgeIds = true; // `if (c1 == c) other = c2`
      if (pairTest)
        (equality ? res_.selfGuard : res_.orderGuard) = true;
      switch (c.getPredicate()) {
      case P::eq: r.d = a == b; break;
      case P::ne: r.d = a != b; break;
      case P::slt: case P::ult: r.d = a < b; break;
      case P::sle: case P::ule: r.d = a <= b; break;
      case P::sgt: case P::ugt: r.d = a > b; break;
      case P::sge: case P::uge: r.d = a >= b; break;
      }
      return r;
    }
    // Intrinsics, either as math ops or as calls to pure runtime functions.
    llvm::StringRef opName = d->getName().getStringRef();
    std::string callee;
    if (auto call = llvm::dyn_cast<fir::CallOp>(d)) {
      if (auto c = call.getCallee())
        callee = c->getLeafReference().str();
      llvm::StringRef cn(callee);
      if (!(cn.starts_with("fir.") || cn.starts_with("llvm.") ||
            cn.starts_with("_FortranAF") || cn.starts_with("_FortranAMod"))) {
        fail("calls a procedure");
        return r;
      }
    } else if (d->getDialect() &&
               d->getDialect()->getNamespace() != "math") {
      fail(("unsupported operation " + opName).str());
      return r;
    }
    if (d->getNumResults() == 0 ||
        !v.getType().isIntOrIndexOrFloat()) {
      fail(("unsupported operation " + opName).str());
      return r;
    }
    if (llvm::isa<math::SqrtOp>(d)) { r.d = flop(std::sqrt(std::fabs(num(0)))); return r; }
    if (llvm::isa<math::AbsFOp, math::AbsIOp>(d)) { r.d = std::fabs(num(0)); return r; }
    if (llvm::isa<math::ExpOp>(d)) { r.d = flop(std::exp(num(0))); return r; }
    if (llvm::isa<math::CopySignOp>(d)) { r.d = std::copysign(num(0), num(1)); return r; }
    if (llvm::isa<math::FmaOp>(d)) { r.d = flop(flop(num(0) * num(1)) + num(2)); return r; }
    if (llvm::isa<math::PowFOp, math::FPowIOp, math::IPowIOp>(d)) {
      double e = num(1), b = num(0);
      r.d = flop(e == std::trunc(e) ? std::pow(b, e) : std::pow(std::fabs(b), e));
      return r;
    }
    // Any other function: a distinct value for distinct arguments.
    uint64_t h = hashString(callee.empty() ? opName : llvm::StringRef(callee));
    for (mlir::Value a : d->getOperands()) {
      double x = eval(a).d;
      uint64_t bits;
      static_assert(sizeof bits == sizeof x);
      std::memcpy(&bits, &x, sizeof x);
      h = mix(h, bits);
    }
    r.d = flop(hashToDouble(h));
    return r;
  }

  Val evalDesignate(hlfir::DesignateOp des) {
    Val b = eval(des.getMemref());
    Val r = b;
    if (auto comp = des.getComponent()) {
      r.addr = mix(r.addr, hashString(*comp));
      r.base += "%" + comp->str();
      if (!r.expr.empty())
        r.expr += "%" + comp->str();
    }
    auto triplet = des.getIsTriplet();
    if (llvm::is_contained(triplet, true)) {
      fail("array section");
      return r;
    }
    double constIdx = 0;
    bool atEdge = false;
    for (mlir::Value idx : des.getIndices()) {
      double x = eval(idx).d;
      r.atI |= x == o_.i;
      r.atK |= x == o_.k;
      r.atEntry |= x == o_.entry;
      atEdge |= edgeIds_ && x == kEdge;
      if (suspectEdge_.count(x))
        res_.edgeIds = true;
      if (x >= 1 && x <= 64)
        constIdx = x;
      uint64_t bits;
      std::memcpy(&bits, &x, sizeof x);
      r.addr = mix(r.addr, bits);
    }
    if (atEdge)
      edgeAddrs_[r.addr] = {r.base, constIdx};
    return r;
  }

  Val evalLoad(fir::LoadOp ld) {
    Val a = eval(ld.getMemref());
    mlir::Type t = ld.getType();
    if (!t.isIntOrFloat() && !llvm::isa<fir::LogicalType>(t))
      return a; // pointer or descriptor: stands for what it refers to
    Val r;
    bool selfUpdate = !inPrologue_ && loadIsSelfUpdate(ld);
    if (!selfUpdate) {
      if (a.atK)
        res_.readAtK.insert(a.base);
      if (a.atI)
        res_.readAtI.insert(a.base);
    }
    if (selfUpdate && !writes_.count(a.addr) && !a.atEntry &&
        !startValue_.count(a.addr)) {
      // First touch of an accumulator. The prologue's `s = 0` must not make
      // `s + f` look like `f`.
      env_[a.addr] = startValue_[a.addr] = rowValue(a.addr);
    }
    if (auto it = env_.find(a.addr); it != env_.end()) {
      r.d = it->second;
      return r;
    }
    bool isInt = t.isInteger();
    if (isInt && edgeIds_)
      if (auto e = edgeAddrs_.find(a.addr); e != edgeAddrs_.end()) {
        // The two cells of an edge, told apart by constant subscript, or by
        // array when they are stored separately.
        double which = e->second.second;
        if (which == 0) {
          auto [it, isNew] = endArrays_.emplace(e->second.first,
                                                endArrays_.size() + 1);
          (void)isNew;
          which = static_cast<double>(it->second);
        }
        r.d = which == 1 ? kEntityI : kEntityK;
        return r;
      }
    if (isInt && a.atEntry) {
      res_.colArrays.insert(a.base);
      if (res_.colName.empty()) {
        res_.colName = leafName(inv_, a.base);
        res_.colExpr = a.expr;
      }
      r.d = edgeIds_ ? kEdge : o_.k;
      return r;
    }
    if (isInt) {
      uint64_t h = mix(a.addr, seed_);
      r.d = static_cast<double>(100000 + h % 800000);
      if (a.atK)
        suspectEdge_.insert(r.d);
      return r;
    }
    if (a.atEntry) {
      res_.readAtEntry.insert(a.base);
      res_.entryArrays[a.base] = {a.expr, bytesOf(t)};
      if (entrySigns_) {
        // Same magnitude for (i,k) and (k,i): drop the entry id from the hash.
        double sign = 1;
        if (auto s = entrySigns_->find(a.base); s != entrySigns_->end())
          sign = o_.swapped ? s->second : 1;
        r.d = sign * hashToDouble(mix(entryAgnostic(ld), seed_));
        return r;
      }
    }
    r.d = hashToDouble(mix(a.addr, seed_));
    if (llvm::isa<fir::LogicalType>(t))
      r.d = r.d > 0;
    return r;
  }

  uint64_t entryAgnostic(fir::LoadOp ld) {
    auto des =
        stripConvert(ld.getMemref()).getDefiningOp<hlfir::DesignateOp>();
    uint64_t h = hashString(eval(ld.getMemref()).base);
    if (des)
      for (mlir::Value idx : des.getIndices()) {
        double x = eval(idx).d;
        if (x == o_.entry)
          x = kEntryIK;
        uint64_t bits;
        std::memcpy(&bits, &x, sizeof x);
        h = mix(h, bits);
      }
    return h;
  }

  static bool loadIsSelfUpdate(fir::LoadOp ld) {
    return findConsumingUpdate(ld) != nullptr;
  }

  void store(mlir::Value mem, mlir::Value rhs) {
    Val a = eval(mem);
    double v = eval(rhs).d;
    bool isScalar = !stripConvert(mem).getDefiningOp<hlfir::DesignateOp>();
    if (!mem.getType().isIntOrFloat()) {
      auto ref = llvm::dyn_cast<fir::ReferenceType>(mem.getType());
      if (!ref || !(ref.getEleTy().isIntOrFloat() ||
                    llvm::isa<fir::LogicalType>(ref.getEleTy()))) {
        fail("assigns an aggregate");
        return;
      }
    }
    UpdateMatch m = matchSelfUpdate(mem, rhs);
    if (!writes_.count(a.addr)) {
      WriteRecord w{a.base, a.addr, isScalar, a.atI, a.atK, a.atEntry, 0,
                    m.mode};
      auto it = env_.find(a.addr);
      w.delta = it != env_.end() ? it->second : 0.0;
      writes_.emplace(a.addr, w);
    } else if (writes_.at(a.addr).mode != m.mode) {
      writes_.at(a.addr).mode = writes_.at(a.addr).mode ==
                                        mlir::op2map::AccessMode::write
                                    ? mlir::op2map::AccessMode::write
                                    : mlir::op2map::AccessMode::rw;
    }
    env_[a.addr] = v;
  }

  void forget(mlir::Block &b) {
    for (mlir::Operation &op : b) {
      for (mlir::Value r : op.getResults())
        vals_.erase(r.getAsOpaquePointer());
      for (mlir::Region &reg : op.getRegions())
        for (mlir::Block &bb : reg)
          forget(bb);
    }
  }

  void execBlock(mlir::Block &b, bool top) {
    for (mlir::Operation &op : b) {
      if (!res_.ok)
        return;
      execOp(op, top);
    }
  }

  void execOp(mlir::Operation &op, bool top) {
    if (auto st = llvm::dyn_cast<fir::StoreOp>(&op)) {
      mlir::Value src = stripConvert(st.getValue());
      if (llvm::isa<mlir::BlockArgument>(src) ||
          src.getDefiningOp<fir::DoLoopOp>())
        return; // loop variable bookkeeping
      store(st.getMemref(), st.getValue());
    } else if (auto as = llvm::dyn_cast<hlfir::AssignOp>(&op)) {
      store(as.getLhs(), as.getRhs());
    } else if (auto ifOp = llvm::dyn_cast<fir::IfOp>(&op)) {
      if (ifOp.getNumResults() != 0) {
        fail("conditional expression");
        return;
      }
      mlir::Region &taken = eval(ifOp.getCondition()).d != 0
                                ? ifOp.getThenRegion()
                                : ifOp.getElseRegion();
      if (!taken.empty())
        execBlock(taken.front(), false);
    } else if (auto dl = llvm::dyn_cast<fir::DoLoopOp>(&op)) {
      execLoop(dl);
    } else if (op.hasTrait<mlir::OpTrait::IsTerminator>()) {
      return;
    } else if (op.getNumRegions() != 0) {
      fail(("unsupported operation " + op.getName().getStringRef()).str());
    } else if (auto ld = llvm::dyn_cast<fir::LoadOp>(&op)) {
      // Loads must see the memory state at this point.
      if (top && isLoopBookkeeping(ld))
        return;
      eval(ld.getResult());
    } else if (op.getNumResults() == 1 || llvm::isa<hlfir::DeclareOp>(op)) {
      if (!llvm::all_of(op.getResults(),
                        [](mlir::Value r) { return r.use_empty(); }))
        eval(op.getResult(0));
    } else if (op.getNumResults() == 0) {
      fail(("unsupported operation " + op.getName().getStringRef()).str());
    }
  }

  // `load j; j+1; result` at the end of the body.
  static bool isLoopBookkeeping(fir::LoadOp ld) {
    if (!ld->hasOneUse())
      return false;
    mlir::Operation *add = *ld->getUsers().begin();
    return llvm::isa<mlir::arith::AddIOp>(add) && add->hasOneUse() &&
           llvm::isa<fir::ResultOp>(*add->getUsers().begin());
  }

  void execLoop(fir::DoLoopOp dl) {
    auto lb = tryEvalConstInt(dl.getLowerBound());
    auto ub = tryEvalConstInt(dl.getUpperBound());
    auto st = tryEvalConstInt(dl.getStep());
    if (!lb || !ub || !st || *st == 0 || *ub - *lb >= kMaxInnerTrip) {
      fail("nested loop with non-constant bounds");
      return;
    }
    mlir::Value slot = findIVSlot(dl);
    for (int64_t x = *lb; *st > 0 ? x <= *ub : x >= *ub; x += *st) {
      forget(*dl.getBody());
      if (slot)
        env_[eval(slot).addr] = static_cast<double>(x);
      Val iv;
      iv.d = static_cast<double>(x);
      vals_[dl.getInductionVar().getAsOpaquePointer()] = iv;
      execBlock(*dl.getBody(), true);
      if (!res_.ok)
        return;
    }
  }

  const FunctionInventory &inv_;
  fir::DoLoopOp outer_, inner_;
  mlir::Value outerSlot_, innerSlot_;
  uint64_t seed_;
  Orientation o_;
  bool edgeIds_;
  const std::map<std::string, int> *entrySigns_;
  int ops_ = 0;
  EvalResult res_;
  std::unordered_map<const void *, Val> vals_;
  std::map<uint64_t, double> env_;
  std::map<uint64_t, WriteRecord> writes_;
  std::map<uint64_t, std::pair<std::string, double>> edgeAddrs_;
  std::map<std::string, size_t> endArrays_;
  std::set<double> suspectEdge_;
  std::map<uint64_t, double> startValue_;
  bool inPrologue_ = false;
};

bool close(double a, double b) {
  return std::fabs(a - b) <= 1e-11 * std::max(std::fabs(a), std::fabs(b));
}

// Number of values that differ in magnitude.
size_t distinctMagnitudes(std::vector<double> v) {
  for (double &x : v)
    x = std::fabs(x);
  std::sort(v.begin(), v.end());
  size_t n = 0;
  for (size_t i = 0; i < v.size(); ++i)
    n += i == 0 || !close(v[i], v[i - 1]);
  return n;
}

struct PairOutcome {
  bool ok = true;
  std::string why;
  double row = 0, pair = 0;
  bool symmetric = true, antisymmetric = true;
};

} // namespace

std::vector<CsrLoopInfo> analyzeCsrLoops(const FunctionInventory &inv) {
  std::vector<CsrLoopInfo> out;
  for (fir::DoLoopOp inner : inv.doLoops) {
    auto outer = inner->getParentOfType<fir::DoLoopOp>();
    if (!outer)
      continue;
    mlir::Value outerSlot = findIVSlot(outer), innerSlot = findIVSlot(inner);
    if (!outerSlot || !innerSlot)
      continue;
    RowBound hi = matchRowBound(inner.getUpperBound(), outer, outerSlot,
                                inner, inv);
    if (!hi.ok)
      continue;
    RowBound lo = matchRowBound(inner.getLowerBound(), outer, outerSlot,
                                inner, inv);

    CsrLoopInfo info;
    info.funcSym = inv.symName;
    info.funcDisplay = inv.displayName;
    info.sourceFile = extractSourceFile(outer.getLoc());
    info.outerLine = extractSourceLine(outer.getLoc());
    info.innerLine = extractSourceLine(inner.getLoc());
    info.outerOp = outer;
    info.innerOp = inner;
    if (lo.ok && lo.array.key == hi.array.key &&
        hi.rowShift == lo.rowShift + 1)
      info.rowForm = "offsets";
    else if (lo.ok)
      info.rowForm = "start_end";
    else if (tryEvalConstInt(inner.getLowerBound()))
      info.rowForm = "counts";
    else
      continue;
    info.rowName = leafName(inv, hi.array.key);
    info.rowExpr = hi.array.expr;

    const Orientation fwd{kEntityI, kEntityK, kEntryIK, false};
    const Orientation rev{kEntityK, kEntityI, kEntryKI, true};
    auto evalOnce = [&](uint64_t seed, const Orientation &o, bool edgeIds,
                        const std::map<std::string, int> *signs) {
      return BodyInterpreter(inv, outer, inner, outerSlot, innerSlot, seed, o,
                             edgeIds, signs)
          .run();
    };

    EvalResult first = evalOnce(1, fwd, false, nullptr);
    bool edgeIds = first.edgeIds;
    if (edgeIds)
      first = evalOnce(1, fwd, true, nullptr);
    info.colName = first.colName;
    info.colExpr = first.colExpr;
    info.entries = first.colArrays.empty() ? "none"
                   : edgeIds               ? "edge_ids"
                                           : "neighbor_ids";
    info.orderGuard = first.orderGuard;
    info.selfGuard = first.selfGuard;
    if (!first.ok) {
      info.whyNotEvaluated = first.why;
      info.whyOther = first.why;
      out.push_back(std::move(info));
      continue;
    }

    // Collect effects over all trials: branches may differ.
    std::set<std::string> readK = first.readAtK, readI = first.readAtI;
    std::map<uint64_t, WriteRecord> writes;
    std::map<std::string, std::pair<std::string, int>> entryArrays;
    for (int t = 1; t <= kTrials; ++t)
      for (const Orientation &o : {fwd, rev}) {
        EvalResult r = evalOnce(t, o, edgeIds, nullptr);
        readK.insert(r.readAtK.begin(), r.readAtK.end());
        readI.insert(r.readAtI.begin(), r.readAtI.end());
        entryArrays.insert(r.entryArrays.begin(), r.entryArrays.end());
        info.orderGuard |= r.orderGuard;
        for (const WriteRecord &w : r.writes)
          writes.emplace(w.addr, w);
      }

    // Locals recomputed for every entry are not results.
    using Mode = mlir::op2map::AccessMode;
    bool atI = false, atK = false, atEntry = false, plain = false;
    bool additive = true, extremum = false;
    std::set<std::string> writtenArrays;
    for (auto &[_, w] : writes) {
      bool temp = w.scalar && w.mode == Mode::write;
      if (temp)
        continue;
      if (!w.scalar)
        writtenArrays.insert(w.base);
      if (w.atEntry && !w.atI && !w.atK) {
        atEntry = true;
        std::string name = leafName(inv, w.base);
        if (!llvm::is_contained(info.writtenEntryArrays, name))
          info.writtenEntryArrays.push_back(name);
        continue;
      }
      if (w.mode == Mode::min || w.mode == Mode::max)
        extremum = true;
      else if (w.mode != Mode::inc)
        plain = true;
      additive &= w.mode == Mode::inc;
      if (w.scalar) {
        info.needsRowTemp = true;
        atI = true;
      } else {
        atI |= w.atI;
        atK |= w.atK;
        if (!w.atI && !w.atK)
          plain = true;
      }
    }

    // Arrays the outer body writes outside the inner loop.
    std::set<std::string> writtenInRow = writtenArrays;
    walkOpsIterative<hlfir::AssignOp>(
        outer.getOperation(), [&](hlfir::AssignOp as) {
          auto des =
              stripConvert(as.getLhs()).getDefiningOp<hlfir::DesignateOp>();
          if (!des)
            return;
          PathInfo p = describePath(as.getLhs(), inv);
          if (p.ok)
            writtenInRow.insert(p.key);
        });
    bool recurrence = llvm::any_of(
        readK, [&](const std::string &a) { return writtenInRow.count(a); });

    if (recurrence)
      info.kind = "recurrence";
    else if (plain)
      info.whyOther = "assigns rather than accumulates";
    else if (atEntry && !atI && !atK)
      info.kind = "entry_update";
    else if (atEntry)
      info.whyOther = "updates entries and rows";
    else if (atK)
      info.kind = "pair_scatter";
    else if (atI)
      info.kind = extremum ? "gather_extremum" : "gather";
    else
      info.whyOther = "no result found";

    if (info.kind == "gather" || info.kind == "gather_extremum") {
      auto evalPair = [&](const std::map<std::string, int> *signs) {
        PairOutcome po;
        for (int t = 1; t <= kTrials; ++t) {
          EvalResult a = evalOnce(t, fwd, edgeIds, signs);
          EvalResult b = evalOnce(t, rev, edgeIds, signs);
          if (!a.ok || !b.ok) {
            po.ok = false;
            po.why = a.ok ? b.why : a.why;
            return po;
          }
          po.row += static_cast<double>(distinctMagnitudes(a.flopValues) +
                                        distinctMagnitudes(b.flopValues)) /
                    2;
          std::vector<double> all = a.flopValues;
          all.insert(all.end(), b.flopValues.begin(), b.flopValues.end());
          po.pair += static_cast<double>(distinctMagnitudes(std::move(all)));
          std::vector<double> da, db;
          for (const WriteRecord &w : a.writes)
            if (w.mode != Mode::write)
              da.push_back(w.delta);
          for (const WriteRecord &w : b.writes)
            if (w.mode != Mode::write)
              db.push_back(w.delta);
          // Locations are keyed by address, whose order may differ between
          // orientations, so match values as sets.
          auto matches = [&](double sign) {
            if (da.size() != db.size() || da.empty())
              return false;
            std::vector<double> x = da, y = db;
            for (double &v : y)
              v *= sign;
            std::sort(x.begin(), x.end());
            std::sort(y.begin(), y.end());
            for (size_t i = 0; i < x.size(); ++i)
              if (std::fabs(x[i] - y[i]) >
                  1e-9 * (1 + std::fabs(x[i]) + std::fabs(y[i])))
                return false;
            return true;
          };
          po.symmetric &= matches(1);
          po.antisymmetric &= matches(-1);
        }
        po.row /= kTrials;
        po.pair /= kTrials;
        return po;
      };

      PairOutcome general = evalPair(nullptr);
      info.evaluated = general.ok;
      info.whyNotEvaluated = general.why;
      if (general.ok) {
        info.flopsPerEntry = general.row;
        info.flopsPerPairGeneral = general.pair;
        info.flopsPerPairAssumed = general.pair;
        PairOutcome best = general;
        std::vector<std::string> names;
        for (auto &[k, _] : entryArrays)
          names.push_back(k);
        std::map<std::string, int> bestSigns;
        size_t combos = names.empty()       ? 0
                        : names.size() <= 4 ? (size_t(1) << names.size())
                                            : 1;
        for (size_t mask = 0; mask < combos; ++mask) {
          std::map<std::string, int> signs;
          for (size_t n = 0; n < names.size(); ++n)
            signs[names[n]] = (n < 4 && (mask >> n & 1)) ? -1 : 1;
          PairOutcome po = evalPair(&signs);
          bool better =
              po.ok &&
              (po.pair < best.pair - 1e-9 ||
               (po.pair < best.pair + 1e-9 && !best.symmetric &&
                !best.antisymmetric && (po.symmetric || po.antisymmetric)));
          if (better) {
            best = po;
            bestSigns = signs;
          }
        }
        info.flopsPerPairAssumed = best.pair;
        info.pairSymmetry = best.symmetric       ? "symmetric"
                            : best.antisymmetric ? "antisymmetric"
                                                 : "none";
        for (auto &[k, e] : entryArrays) {
          CsrEntryArray ea;
          ea.localExpr = e.first;
          ea.elemBytes = e.second;
          ea.name = leafName(inv, k);
          if (auto s = bestSigns.find(k); s != bestSigns.end() && s->second < 0)
            ea.assumed = "antisymmetric";
          info.entryArrays.push_back(std::move(ea));
        }
      }
    } else {
      for (auto &[k, e] : entryArrays) {
        CsrEntryArray ea;
        ea.localExpr = e.first;
        ea.elemBytes = e.second;
        ea.name = leafName(inv, k);
        info.entryArrays.push_back(std::move(ea));
      }
    }

    if (info.kind == "recurrence")
      info.verdict = "keep_in_solver";
    else if (info.kind == "pair_scatter")
      info.verdict = "already_edge_loop";
    else if (info.kind == "entry_update")
      info.verdict = "entry_loop";
    else if (info.evaluated && info.entries != "none") {
      // The two accumulations always remain, so compare against 2 rows and
      // call it a saving from 20% up.
      double rowPair = 2 * info.flopsPerEntry;
      // Swapping i and k only makes sense if both number the same set.
      bool sameSet = edgeIds || llvm::any_of(readK, [&](const std::string &a) {
                       return readI.count(a);
                     });
      if (!sameSet || rowPair == 0)
        info.verdict = "edge_loop_same_flops";
      else if (info.flopsPerPairGeneral <= 0.8 * rowPair)
        info.verdict = "edge_loop_saves_flops";
      else if (info.flopsPerPairAssumed <= 0.8 * rowPair)
        info.verdict = "edge_loop_saves_flops_if_values";
      else
        info.verdict = "edge_loop_same_flops";
    }
    out.push_back(std::move(info));
  }
  return out;
}

namespace {

// `e` without added or subtracted constants.
const SymbolicExpr *stripShift(const SymbolicExpr *e) {
  while (e) {
    if (e->kind == ExprKind::Affine && e->affineScale == 1 && e->affineBase)
      e = e->affineBase.get();
    else if (e->kind == ExprKind::Binary &&
             (e->binOp == BinaryOp::Add || e->binOp == BinaryOp::Sub) &&
             e->rhs && e->rhs->kind == ExprKind::ConstInt)
      e = e->lhs.get();
    else if (e->kind == ExprKind::Binary && e->binOp == BinaryOp::Add &&
             e->lhs && e->lhs->kind == ExprKind::ConstInt)
      e = e->rhs.get();
    else
      break;
  }
  return e;
}

std::string whyUnmatched(const AnalyzedLoop &outer,
                         const AnalyzedLoop::VariableArityLoop &v) {
  const SymbolicExpr *lo = stripShift(v.lower.get());
  const SymbolicExpr *hi = stripShift(v.upper.get());
  auto isRead = [](const SymbolicExpr *e) {
    return e && e->kind == ExprKind::ArrayRead;
  };
  for (const SymbolicExpr *e : {lo, hi})
    if (e && e->indirectionDepth() >= 2 && e->dependsOnLoopIV(v.outerLoopId))
      return "row number is itself read from an array";
  if (!isRead(hi))
    return isRead(lo) ? "only the lower bound is an array element"
                      : "bound combines an array element with other values";
  if (!isRead(lo) && !(lo && lo->kind == ExprKind::ConstInt))
    return "lower bound is neither constant nor an array element";
  auto parent = v.op->getParentOfType<fir::DoLoopOp>();
  if (!parent || parent.getOperation() != outer.anchorOp)
    return "another loop lies between the row loop and the entry loop";
  return "bounds reach the loop in a form that is not recognised";
}

} // namespace

CsrLoopInfo
describeUnmatchedCsrLoop(const AnalyzedLoop &outer,
                         const AnalyzedLoop::VariableArityLoop &v) {
  CsrLoopInfo info;
  info.funcSym = outer.enclosingFuncSym;
  info.funcDisplay = outer.enclosingFuncDisplay;
  info.sourceFile = outer.sourceFile;
  info.outerLine = outer.sourceLine;
  info.innerLine = extractSourceLine(v.op->getLoc());
  info.outerOp = outer.anchorOp;
  info.innerOp = v.op;
  info.rowForm = "unmatched";
  info.rowExpr = (v.lower ? v.lower->toString() : "?") + ".." +
                 (v.upper ? v.upper->toString() : "?");
  info.whyOther = whyUnmatched(outer, v);
  info.whyNotEvaluated = info.whyOther;
  return info;
}

} // namespace fua
