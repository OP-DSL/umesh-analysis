//===- SymbolicExpr.h - Symbolic extent & array subscript DAG ---*- C++ -*-===//

#ifndef FUA_ANALYSIS_SYMBOLICEXPR_H
#define FUA_ANALYSIS_SYMBOLICEXPR_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fua {

struct SymbolicExpr;
using ExprPtr = std::shared_ptr<const SymbolicExpr>;

enum class ExprKind {
  ConstInt,
  ScalarVar,  // e.g. formal param, global scalar, struct field path "sizes%nel"
  LoopIV,     // loop induction variable with unique loopId
  Affine,     // scale * base + offset
  ArrayRead,  // array(sub_0, sub_1, ...) -> represents indirection!
  Binary,     // add, sub, mul, div, mod, neg, abs, min, max
  Unknown     // unanalyzed IR op fingerprint
};

enum class BinaryOp { Add, Sub, Mul, Div, Mod, Neg, Abs, Min, Max };

struct SymbolicExpr {
  ExprKind kind = ExprKind::Unknown;

  // ConstInt
  int64_t constVal = 0;

  // ScalarVar / LoopIV / ArrayRead / Unknown
  std::string name;
  std::string canonicalKey; // stable ID (e.g. storage ID or arg key)

  // LoopIV
  int loopId = -1;
  bool isFixedSmallRange = false;
  int64_t rangeLow = 1;
  int64_t rangeHigh = -1;

  // Affine
  int64_t affineScale = 1;
  int64_t affineOffset = 0;
  ExprPtr affineBase;

  // ArrayRead
  std::vector<ExprPtr> subscripts;

  // Binary
  BinaryOp binOp = BinaryOp::Add;
  ExprPtr lhs;
  ExprPtr rhs;

  // Bounded DAG complexity metadata (prevents exponential blowup / stack overflow
  // when a local scalar is repeatedly reassigned inside a loop body).
  int treeDepth = 0;
  int treeSize = 1;

  static constexpr int kMaxTreeDepth = 24;
  static constexpr int kMaxTreeSize = 256;

  // Constructors / helpers
  static ExprPtr makeConst(int64_t v);
  static ExprPtr makeScalar(std::string canonicalKey, std::string displayName);
  static ExprPtr makeLoopIV(int loopId, std::string name,
                            bool isFixedSmall = false, int64_t lo = 1,
                            int64_t hi = -1);
  static ExprPtr makeAffine(int64_t scale, ExprPtr base, int64_t offset);
  static ExprPtr makeArrayRead(std::string arrayKey, std::string arrayName,
                               std::vector<ExprPtr> subs);
  static ExprPtr makeBinary(BinaryOp op, ExprPtr lhs, ExprPtr rhs = nullptr);
  static ExprPtr makeUnknown(std::string opFingerprint);

  // Algebraic helpers
  static ExprPtr add(ExprPtr a, ExprPtr b);
  static ExprPtr sub(ExprPtr a, ExprPtr b);
  static ExprPtr mul(ExprPtr a, ExprPtr b);
  static ExprPtr neg(ExprPtr a);

  std::string toString() const;
  bool equals(const SymbolicExpr &other) const;

  // Maximum nested ArrayRead depth (0 = direct, 1 = single indirection, 2+ = double+)
  int indirectionDepth() const;

  // Collect ordered chain of ArrayReads from outermost (closest to loop IV) to innermost.
  struct ArrayReadRef {
    std::string arrayKey;
    std::string arrayName;
    const SymbolicExpr *node = nullptr;
  };
  void collectArrayReadChain(std::vector<ArrayReadRef> &out) const;

  bool dependsOnLoopIV(int targetLoopId) const;
  bool containsUnknown() const;

  // If this expression is affine in `targetLoopId` (scale * iv + offset), returns {scale, offset}.
  std::optional<std::pair<int64_t, int64_t>>
  extractAffineInIV(int targetLoopId) const;

  // Returns true if expression involves only constants, fixed-range IVs, and unary/binary ops on them.
  bool isConstantOrFixedSmall() const;
};

} // namespace fua

#endif // FUA_ANALYSIS_SYMBOLICEXPR_H
