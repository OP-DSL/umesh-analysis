//===- OP2MapRaising.cpp - Materialize MeshModel into op2map MLIR ---------===//

#include "FUA/Conversion/OP2MapRaising.h"
#include "FUA/Dialect/OP2Map/OP2MapDialect.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/Verifier.h"

#include <unordered_set>

namespace fua {

static mlir::Type safeElementType(mlir::Type ty, mlir::OpBuilder &b) {
  if (!ty)
    return b.getF64Type();
  // Keep clean builtin scalar types when possible; fall back to opaque/i8 for complex fir types.
  if (ty.isIntOrFloat() || llvm::isa<mlir::IndexType>(ty))
    return ty;
  return b.getI8Type();
}

mlir::OwningOpRef<mlir::ModuleOp>
buildOP2MapModule(const MeshModel &model, mlir::MLIRContext &ctx) {
  ctx.getOrLoadDialect<mlir::op2map::OP2MapDialect>();
  mlir::Location loc = mlir::UnknownLoc::get(&ctx);
  mlir::OwningOpRef<mlir::ModuleOp> mod(mlir::ModuleOp::create(loc));
  mlir::OpBuilder b = mlir::OpBuilder::atBlockEnd(mod->getBody());

  auto catalog = mlir::op2map::CatalogOp::create(
      b, loc, b.getStringAttr(model.projectName));
  catalog.getBody().emplaceBlock();
  mlir::OpBuilder cb = mlir::OpBuilder::atBlockEnd(&catalog.getBody().front());

  auto makeIssuesAttr = [&](const std::vector<DiagnosticItem> &issues) {
    llvm::SmallVector<mlir::Attribute> attrs;
    for (const auto &iss : issues) {
      attrs.push_back(mlir::op2map::IssueAttr::get(
          &ctx, cb.getStringAttr(iss.code),
          cb.getStringAttr(severityToString(iss.severity)),
          cb.getStringAttr(iss.detail), cb.getStringAttr(iss.opKind)));
    }
    return cb.getArrayAttr(attrs);
  };

  // 1. Emit op2map.set ops
  for (const auto &s : model.sets) {
    mlir::FlatSymbolRefAttr parentRef =
        s.parentSetSym.empty()
            ? mlir::FlatSymbolRefAttr()
            : mlir::FlatSymbolRefAttr::get(&ctx, s.parentSetSym);
    mlir::StringAttr subKindAttr =
        s.subsetKind.empty() ? mlir::StringAttr()
                             : cb.getStringAttr(s.subsetKind);
    mlir::op2map::SetOp::create(
        cb, loc, cb.getStringAttr(s.symName), cb.getStringAttr(s.extentExpr),
        parentRef, subKindAttr, cb.getBoolAttr(s.isDynamic),
        cb.getStringAttr(s.confidence), cb.getStringAttr(s.inferredFrom));
  }

  // 2. Emit op2map.map ops
  for (const auto &m : model.maps) {
    int64_t arity = m.arity;
    if (m.kind == mlir::op2map::MapKind::fixed_arity && arity <= 0)
      arity = 1;
    mlir::ArrayAttr issAttr =
        m.issues.empty() ? mlir::ArrayAttr() : makeIssuesAttr(m.issues);
    mlir::op2map::MapOp::create(
        cb, loc, cb.getStringAttr(m.symName),
        mlir::FlatSymbolRefAttr::get(&ctx, m.fromSetSym),
        mlir::FlatSymbolRefAttr::get(&ctx, m.toSetSym),
        cb.getI64IntegerAttr(arity),
        mlir::op2map::MapKindAttr::get(&ctx, m.kind),
        cb.getStringAttr(m.displayName), cb.getI32IntegerAttr(m.indexBase),
        cb.getStringAttr(m.layout), issAttr);
  }

  // 3. Emit op2map.dat ops
  for (const auto &d : model.dats) {
    llvm::SmallVector<int64_t> shapeVec(d.perEntityShape.begin(),
                                        d.perEntityShape.end());
    if (shapeVec.empty())
      shapeVec.push_back(1);
    mlir::ArrayAttr scratchSetsAttr;
    if (!d.scratchSets.empty()) {
      llvm::SmallVector<mlir::Attribute> ss;
      for (const auto &s : d.scratchSets)
        ss.push_back(cb.getStringAttr(s));
      scratchSetsAttr = cb.getArrayAttr(ss);
    }
    mlir::op2map::DatOp::create(
        cb, loc, cb.getStringAttr(d.symName),
        mlir::FlatSymbolRefAttr::get(&ctx, d.setSym),
        mlir::TypeAttr::get(safeElementType(d.elementType, cb)),
        cb.getDenseI64ArrayAttr(shapeVec), cb.getStringAttr(d.storageKind),
        cb.getStringAttr(d.aliasGroup), cb.getBoolAttr(d.scratchConflict),
        scratchSetsAttr);
  }

  // 4. Emit op2map.loop ops (ensuring unique MLIR symbol names!)
  std::unordered_set<std::string> usedLoopSyms;
  for (size_t i = 0; i < model.loops.size(); ++i) {
    const auto &lp = model.loops[i];
    std::string sym = lp.loopId;
    if (!usedLoopSyms.insert(sym).second)
      sym += "_" + std::to_string(i);

    llvm::SmallVector<mlir::Attribute> accAttrs;
    for (const auto &a : lp.accesses) {
      std::string tgtLabel = a.targetName;
      if (auto dIt = model.datByStorageId.find(a.targetKey);
          dIt != model.datByStorageId.end())
        tgtLabel = "@" + model.dats[dIt->second].symName;

      llvm::SmallVector<mlir::Attribute> mChain;
      for (size_t k = 0; k < a.mapChainKeys.size(); ++k) {
        if (auto mIt = model.mapByStorageId.find(a.mapChainKeys[k]);
            mIt != model.mapByStorageId.end())
          mChain.push_back(cb.getStringAttr("@" + model.maps[mIt->second].symName));
        else if (k < a.mapChainNames.size())
          mChain.push_back(cb.getStringAttr(a.mapChainNames[k]));
      }
      llvm::SmallVector<mlir::Attribute> cols;
      for (int64_t c : a.mapCols)
        cols.push_back(cb.getI64IntegerAttr(c));
      llvm::SmallVector<mlir::Attribute> callees;
      for (const auto &c : a.calleePath)
        callees.push_back(cb.getStringAttr(c));

      accAttrs.push_back(mlir::op2map::AccessAttr::get(
          &ctx, cb.getStringAttr(tgtLabel), cb.getStringAttr(a.targetKind),
          a.mode, a.indirectionDepth, cb.getArrayAttr(mChain),
          cb.getArrayAttr(cols), cb.getStringAttr(a.componentSelector),
          cb.getArrayAttr(callees)));
    }

    std::string iterSetSym =
        i < model.loopIterationSetSym.size() ? model.loopIterationSetSym[i] : "";
    auto cls = lp.classification;
    if (cls == mlir::op2map::LoopClassification::op2_conformant &&
        iterSetSym.empty()) {
      // Downgrade to underdefined if no resolved set exists (preserving op2map verifier invariant).
      cls = mlir::op2map::LoopClassification::underdefined;
    }

    mlir::FlatSymbolRefAttr iterRef =
        iterSetSym.empty() ? mlir::FlatSymbolRefAttr()
                           : mlir::FlatSymbolRefAttr::get(&ctx, iterSetSym);

    mlir::op2map::LoopOp::create(
        cb, loc, cb.getStringAttr(sym),
        cb.getStringAttr(lp.enclosingFuncDisplay),
        cb.getStringAttr(lp.callContext), cb.getStringAttr(lp.loopKind),
        mlir::op2map::LoopClassificationAttr::get(&ctx, cls), iterRef,
        cb.getStringAttr(lp.boundExprStr), cb.getArrayAttr(accAttrs),
        makeIssuesAttr(lp.issues), cb.getStringAttr(lp.sourceLoc));
  }

  // 5. Emit op2map.off_loop_access ops
  for (const auto &ola : model.offLoopAccesses) {
    mlir::ArrayAttr issAttr =
        ola.issues.empty() ? mlir::ArrayAttr() : makeIssuesAttr(ola.issues);
    mlir::op2map::OffLoopAccessOp::create(
        cb, loc, mlir::FlatSymbolRefAttr::get(&ctx, ola.targetSym),
        cb.getStringAttr(ola.enclosingFuncDisplay), cb.getStringAttr(ola.kind),
        mlir::op2map::AccessModeAttr::get(&ctx, ola.mode),
        cb.getStringAttr(ola.detail), cb.getStringAttr(ola.sourceLoc), issAttr);
  }

  return mod;
}

} // namespace fua
