//===- Anonymizer.cpp - Structural MLIR/HLFIR alpha-renaming & scrubbing --===//

#include "FUA/Dialect/Dialects.h"
#include "FUA/Redaction/Redaction.h"

#include "flang/Optimizer/Dialect/FIRAttr.h"
#include "flang/Optimizer/Dialect/FIROps.h"
#include "flang/Optimizer/Dialect/FIRType.h"
#include "flang/Optimizer/HLFIR/HLFIROps.h"
#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Pass/Pass.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>

namespace fua {

namespace {

bool isStandardRuntimeSymbol(llvm::StringRef sym) {
  return sym.starts_with("_Fortran") || sym.starts_with("llvm.") ||
         sym == "malloc" || sym == "free";
}

bool isStructuralSmallInt(int64_t v) {
  switch (v) {
  case -1:
  case 0:
  case 1:
  case 2:
  case 3:
  case 4:
  case 6:
  case 8:
    return true;
  default:
    return false;
  }
}

std::string padId(const char *prefix, size_t idx) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%s_%04zu", prefix, idx);
  return std::string(buf);
}

class ModuleAnonymizer {
public:
  ModuleAnonymizer(mlir::MLIRContext *ctx, const AnonymizeOptions &opts)
      : ctx_(ctx), opts_(opts) {}

  void run(mlir::ModuleOp mod) {
    // 1. Strip identifying module-level attributes (paths, ident, etc.).
    if (opts_.stripModuleMetadata) {
      llvm::SmallVector<mlir::StringAttr> toRemove;
      for (mlir::NamedAttribute na : mod->getAttrs()) {
        llvm::StringRef k = na.getName().getValue();
        if (k == "llvm.ident" || k == "fir.kindmap" || k == "sym_name" ||
            k.starts_with("dlti."))
          toRemove.push_back(na.getName());
      }
      for (auto k : toRemove)
        mod->removeAttr(k);
    }

    // 2. Build deterministic symbol renaming table for top-level symbols.
    for (mlir::Operation &op : mod.getBody()->getOperations()) {
      auto symAttr =
          op.getAttrOfType<mlir::StringAttr>(mlir::SymbolTable::getSymbolAttrName());
      if (!symAttr)
        continue;
      std::string orig = symAttr.getValue().str();
      if (isStandardRuntimeSymbol(orig))
        continue;
      if (llvm::isa<mlir::func::FuncOp>(&op)) {
        auto fn = llvm::cast<mlir::func::FuncOp>(&op);
        mapSymbol(orig, fn.isDeclaration() ? "ext" : "fn");
      } else if (llvm::isa<fir::GlobalOp>(&op)) {
        if (llvm::StringRef(orig).starts_with("_QQclX"))
          mapSymbol(orig, "str");
        else
          mapSymbol(orig, "glb");
      } else {
        mapSymbol(orig, "sym");
      }
    }

    // Also catch any referenced external symbols inside ops not declared at top level.
    walkOpsIterative(mod.getOperation(), [&](mlir::Operation *op) {
      if (auto call = llvm::dyn_cast<fir::CallOp>(op)) {
        if (auto sym = call.getCalleeAttr()) {
          std::string s = sym.getRootReference().str();
          if (!isStandardRuntimeSymbol(s))
            mapSymbol(s, "ext");
        }
      } else if (auto fcall = llvm::dyn_cast<mlir::func::CallOp>(op)) {
        std::string s = fcall.getCallee().str();
        if (!isStandardRuntimeSymbol(s))
          mapSymbol(s, "ext");
      } else if (auto ao = llvm::dyn_cast<fir::AddrOfOp>(op)) {
        std::string s = ao.getSymbol().getRootReference().str();
        if (!isStandardRuntimeSymbol(s))
          mapSymbol(s, llvm::StringRef(s).starts_with("_QQclX") ? "str" : "glb");
      }
      // References held in any other attribute, such as `fir.host_symbol` of an
      // internal procedure whose host is not part of this module.
      op->getAttrDictionary().walk([&](mlir::SymbolRefAttr ref) {
        std::string s = ref.getRootReference().str();
        if (!isStandardRuntimeSymbol(s))
          mapSymbol(s, "ext");
      });
    });

    // 3. Collect all RecordTypes and build deep anonymized RecordTypes + field name map.
    //    Use AttrTypeReplacer so EVERY nested type (inside boxes, arrays, refs, func types,
    //    block arguments, attributes) is rewritten consistently!
    mlir::AttrTypeReplacer replacer;

    replacer.addReplacement(
        [&](fir::RecordType recTy)
            -> std::pair<mlir::Type, mlir::WalkResult> {
          return {getOrQueueAnonRecordType(recTy), mlir::WalkResult::skip()};
        });

    replacer.addReplacement([&](mlir::FlatSymbolRefAttr symRef) -> mlir::Attribute {
      std::string orig = symRef.getValue().str();
      if (isStandardRuntimeSymbol(orig))
        return symRef;
      auto it = symMap_.find(orig);
      if (it != symMap_.end())
        return mlir::FlatSymbolRefAttr::get(ctx_, it->second);
      return symRef;
    });

    replacer.addReplacement([&](mlir::SymbolRefAttr symRef) -> mlir::Attribute {
      std::string orig = symRef.getRootReference().str();
      if (isStandardRuntimeSymbol(orig))
        return symRef;
      auto it = symMap_.find(orig);
      if (it != symMap_.end())
        return mlir::SymbolRefAttr::get(ctx_, it->second,
                                        symRef.getNestedReferences());
      return symRef;
    });

    // Record original RecordType names on hlfir.designate, fir.field_index, and
    // fir.insert_value / fir.extract_value BEFORE replacing types so we can
    // update field name strings accurately (and prune unused OOP struct fields)!
    std::unordered_map<mlir::Operation *, std::pair<std::string, std::string>>
        designateCompOrigins;
    std::unordered_map<mlir::Operation *, std::pair<std::string, std::string>>
        fieldIndexOrigins;
    std::unordered_map<mlir::Operation *,
                       std::vector<std::pair<size_t, std::pair<std::string, std::string>>>>
        coorFieldOrigins;
    referencedFields_.clear();
    unsafeToDropFields_.clear();

    auto markTypeUnsafe = [&](mlir::Type ty) {
      if (!ty)
        return;
      auto ti = inspectFortranType(ty);
      if (ti.isDerivedType && !ti.derivedTypeName.empty())
        unsafeToDropFields_.insert(ti.derivedTypeName);
    };

    walkOpsIterative(mod.getOperation(), [&](mlir::Operation *op) {
      if (auto des = llvm::dyn_cast<hlfir::DesignateOp>(op)) {
        if (auto comp = des.getComponent()) {
          auto memTyInfo = inspectFortranType(des.getMemref().getType());
          if (memTyInfo.isDerivedType) {
            std::string fn = comp->getValue().str();
            designateCompOrigins[op] = {memTyInfo.derivedTypeName, fn};
            referencedFields_[memTyInfo.derivedTypeName].insert(fn);
          }
        }
      } else if (auto fi = llvm::dyn_cast<fir::FieldIndexOp>(op)) {
        if (auto recTy = llvm::dyn_cast<fir::RecordType>(fi.getOnType())) {
          std::string rn = recTy.getName().str();
          std::string fn = fi.getFieldId().str();
          fieldIndexOrigins[op] = {rn, fn};
          referencedFields_[rn].insert(fn);
        }
      } else if (llvm::isa<fir::InsertValueOp, fir::ExtractValueOp>(op)) {
        if (auto coor = op->getAttrOfType<mlir::ArrayAttr>("coor")) {
          std::vector<std::pair<size_t, std::pair<std::string, std::string>>>
              entries;
          for (size_t i = 0; i < coor.size(); ++i) {
            if (auto sa = llvm::dyn_cast<mlir::StringAttr>(coor[i])) {
              std::string recName;
              if (i + 1 < coor.size()) {
                if (auto ta = llvm::dyn_cast<mlir::TypeAttr>(coor[i + 1])) {
                  if (auto rt = llvm::dyn_cast<fir::RecordType>(ta.getValue()))
                    recName = rt.getName().str();
                }
              }
              std::string fn = sa.getValue().str();
              entries.push_back({i, {recName, fn}});
              if (!recName.empty())
                referencedFields_[recName].insert(fn);
            } else if (llvm::isa<mlir::IntegerAttr>(coor[i])) {
              // Integer-indexed aggregate access -> keep field ordinals intact
              if (op->getNumOperands() > 0)
                markTypeUnsafe(op->getOperand(0).getType());
            }
          }
          if (!entries.empty())
            coorFieldOrigins[op] = std::move(entries);
        }
      } else if (auto coord = llvm::dyn_cast<fir::CoordinateOp>(op)) {
        markTypeUnsafe(coord.getRef().getType());
      } else if (auto g = llvm::dyn_cast<fir::GlobalOp>(op)) {
        if (g.getInitVal().has_value() || !g.getRegion().empty())
          markTypeUnsafe(g.getType());
      } else if (llvm::isa<fir::TypeInfoOp>(op)) {
        for (auto na : op->getAttrs()) {
          if (auto ta = llvm::dyn_cast<mlir::TypeAttr>(na.getValue()))
            markTypeUnsafe(ta.getValue());
        }
      }
    });

    // Apply deep type & symbol-ref replacement across the entire module iteratively
    // (avoids MLIR's recursive AttrTypeReplacer::recursivelyReplaceElementsIn walk),
    // then finalize queued RecordTypes in a second non-reentrant pass so self-recursive
    // and mutually-recursive derived types anonymize cleanly with zero leaks!
    walkOpsIterative(mod.getOperation(), [&](mlir::Operation *op) {
      replacer.replaceElementsIn(op, /*replaceAttrs=*/true,
                                 /*replaceLocs=*/false,
                                 /*replaceTypes=*/true);
    });
    finalizePendingRecordTypes(replacer);

    // 4. Rename op-level names, locations, attributes, string globals, and numeric constants.
    size_t lineCounter = 1;
    mod->setLoc(mlir::FileLineColLoc::get(ctx_, "unit_0001", 0, 0));

    walkOpsIterative(mod.getOperation(), [&](mlir::Operation *op) {
      if (op == mod.getOperation())
        return;

      // Scrub location -> synthetic unit_0001:N:1
      op->setLoc(mlir::FileLineColLoc::get(ctx_, "unit_0001", lineCounter++, 1));

      // Rename top-level symbol definition name
      if (auto symAttr =
              op->getAttrOfType<mlir::StringAttr>(mlir::SymbolTable::getSymbolAttrName())) {
        std::string orig = symAttr.getValue().str();
        if (auto it = symMap_.find(orig); it != symMap_.end())
          op->setAttr(mlir::SymbolTable::getSymbolAttrName(),
                      mlir::StringAttr::get(ctx_, it->second));
      }

      // Rename func arg attributes (`fir.bindc_name`) & arg locs
      if (auto fn = llvm::dyn_cast<mlir::func::FuncOp>(op)) {
        for (unsigned i = 0; i < fn.getNumArguments(); ++i) {
          if (auto bn = fn.getArgAttrOfType<mlir::StringAttr>(i, "fir.bindc_name")) {
            fn.setArgAttr(i, "fir.bindc_name",
                          mlir::StringAttr::get(ctx_, mapVarName(bn.getValue())));
          }
          if (!fn.isDeclaration() && !fn.getBlocks().empty())
            fn.getArgument(i).setLoc(
                mlir::FileLineColLoc::get(ctx_, "unit_0001", 1, i + 1));
        }
        // Strip discardable source-name attrs on func. The main program keeps
        // its name in `fir.bindc_name`, as bind(C) procedures do.
        fn->removeAttr("fir.internal_name");
        fn->removeAttr("fir.bindc_name");
      }

      // Rename hlfir.declare uniq_name
      if (auto decl = llvm::dyn_cast<hlfir::DeclareOp>(op)) {
        std::string anonVar = mapVarName(decl.getUniqName());
        decl.setUniqNameAttr(mlir::StringAttr::get(ctx_, anonVar));
      }

      // Rename fir.alloca / fir.allocmem bindc_name & uniq_name
      if (auto alloca = llvm::dyn_cast<fir::AllocaOp>(op)) {
        if (auto bn = alloca.getBindcName())
          alloca.setBindcNameAttr(mlir::StringAttr::get(ctx_, mapVarName(*bn)));
        if (auto un = alloca.getUniqName())
          alloca.setUniqNameAttr(mlir::StringAttr::get(ctx_, mapVarName(*un)));
      }
      if (auto allocm = llvm::dyn_cast<fir::AllocMemOp>(op)) {
        if (auto bn = allocm.getBindcName())
          allocm.setBindcNameAttr(mlir::StringAttr::get(ctx_, mapVarName(*bn)));
        if (auto un = allocm.getUniqName()) {
          if (!un->starts_with(".tmp"))
            allocm.setUniqNameAttr(mlir::StringAttr::get(ctx_, mapVarName(*un)));
        }
      }

      // Update hlfir.designate `component` attr to match anonymized RecordType field name!
      if (auto des = llvm::dyn_cast<hlfir::DesignateOp>(op)) {
        auto it = designateCompOrigins.find(op);
        if (it != designateCompOrigins.end()) {
          std::string key = it->second.first + "::" + it->second.second;
          auto fIt = fieldNameMap_.find(key);
          if (fIt != fieldNameMap_.end())
            des.setComponentAttr(mlir::StringAttr::get(ctx_, fIt->second));
          else
            des.setComponentAttr(
                mlir::StringAttr::get(ctx_, mapVarName(it->second.second)));
        }
      }

      // Anonymize Fortran 2003/2008 OOP type-bound dispatch & field ops
      if (auto disp = llvm::dyn_cast<fir::DispatchOp>(op)) {
        std::string origMeth = disp.getMethod().str();
        disp.setMethodAttr(
            mlir::StringAttr::get(ctx_, mapSymbol(origMeth, "meth")));
      } else if (auto dt = llvm::dyn_cast<fir::DTEntryOp>(op)) {
        std::string origMeth = dt.getMethod().str();
        dt.setMethodAttr(
            mlir::StringAttr::get(ctx_, mapSymbol(origMeth, "meth")));
      } else if (auto fi = llvm::dyn_cast<fir::FieldIndexOp>(op)) {
        auto it = fieldIndexOrigins.find(op);
        if (it != fieldIndexOrigins.end()) {
          std::string key = it->second.first + "::" + it->second.second;
          auto fIt = fieldNameMap_.find(key);
          std::string anonField = fIt != fieldNameMap_.end()
                                      ? fIt->second
                                      : mapVarName(it->second.second);
          fi.setFieldIdAttr(mlir::StringAttr::get(ctx_, anonField));
        }
      } else if (llvm::isa<fir::InsertValueOp, fir::ExtractValueOp>(op)) {
        auto it = coorFieldOrigins.find(op);
        if (it != coorFieldOrigins.end()) {
          if (auto coor = op->getAttrOfType<mlir::ArrayAttr>("coor")) {
            llvm::SmallVector<mlir::Attribute> newCoor(coor.begin(), coor.end());
            for (const auto &[idx, recAndField] : it->second) {
              std::string key =
                  recAndField.first + "::" + recAndField.second;
              auto fIt = fieldNameMap_.find(key);
              std::string anonField = fIt != fieldNameMap_.end()
                                          ? fIt->second
                                          : mapVarName(recAndField.second);
              newCoor[idx] = mlir::StringAttr::get(ctx_, anonField);
            }
            op->setAttr("coor", mlir::ArrayAttr::get(ctx_, newCoor));
          }
        }
      }

      // Scrub fir.global string/array initializers
      if (auto g = llvm::dyn_cast<fir::GlobalOp>(op)) {
        if (opts_.scrubStringLiterals) {
          if (auto initVal = g.getInitVal()) {
            if (auto strAttr = llvm::dyn_cast<mlir::StringAttr>(*initVal)) {
              std::string scrubbed(strAttr.getValue().size(), 'X');
              g.setInitValAttr(mlir::StringAttr::get(ctx_, scrubbed));
            }
          }
        }
      }

      // Scrub fir.string_lit ops
      if (auto slit = llvm::dyn_cast<fir::StringLitOp>(op)) {
        if (opts_.scrubStringLiterals) {
          if (auto strAttr = llvm::dyn_cast<mlir::StringAttr>(slit.getValue())) {
            std::string scrubbed(strAttr.getValue().size(), 'X');
            slit->setAttr("value", mlir::StringAttr::get(ctx_, scrubbed));
          }
        }
      }

      // Scrub floating-point & non-structural integer constants!
      if (auto cst = llvm::dyn_cast<mlir::arith::ConstantOp>(op)) {
        mlir::Attribute val = cst.getValue();
        if (opts_.scrubFloatConstants) {
          if (auto fp = llvm::dyn_cast<mlir::FloatAttr>(val)) {
            const llvm::APFloat &apf = fp.getValue();
            double canon = apf.isZero() ? 0.0 : (apf.isNegative() ? -1.0 : 1.0);
            cst.setValueAttr(mlir::FloatAttr::get(fp.getType(), canon));
          }
        }
        if (opts_.scrubLargeIntConstants) {
          if (auto ia = llvm::dyn_cast<mlir::IntegerAttr>(val)) {
            mlir::Type ity = ia.getType();
            if (!ity.isInteger(1)) {
              const llvm::APInt &api = ia.getValue();
              if (api.getSignificantBits() <= 64) {
                int64_t v = api.getSExtValue();
                if (!isStructuralSmallInt(v)) {
                  int64_t canon = v > 0 ? 100 : -100;
                  cst.setValueAttr(mlir::IntegerAttr::get(ity, canon));
                }
              } else {
                // Wide integers (e.g., Fortran INTEGER(16) / i128): scrub without
                // calling getSExtValue(), which asserts <= 64 significant bits.
                int64_t canon = api.isNegative() ? -100 : 100;
                cst.setValueAttr(mlir::IntegerAttr::get(
                    ity, llvm::APInt(api.getBitWidth(), canon, /*isSigned=*/true)));
              }
            }
          }
        }
      }
    });
  }

private:
  std::string mapSymbol(const std::string &orig, const char *prefix) {
    auto it = symMap_.find(orig);
    if (it != symMap_.end())
      return it->second;
    std::string mapped = padId(prefix, ++symCounter_);
    symMap_[orig] = mapped;
    return mapped;
  }

  std::string mapVarName(llvm::StringRef orig) {
    std::string k = orig.str();
    auto it = varMap_.find(k);
    if (it != varMap_.end())
      return it->second;
    std::string mapped = padId("v", ++varCounter_);
    varMap_[k] = mapped;
    return mapped;
  }

  fir::RecordType getOrQueueAnonRecordType(fir::RecordType origRec) {
    std::string origName = origRec.getName().str();
    if (auto it = recMap_.find(origName); it != recMap_.end())
      return it->second;

    std::string anonName = padId("T", ++recCounter_);
    fir::RecordType anonRec = fir::RecordType::get(ctx_, anonName);
    recMap_[origName] = anonRec;
    pendingRecords_.emplace_back(origRec, anonRec);
    return anonRec;
  }

  void finalizePendingRecordTypes(mlir::AttrTypeReplacer &replacer) {
    while (!pendingRecords_.empty()) {
      auto [origRec, anonRec] = pendingRecords_.front();
      pendingRecords_.pop_front();
      if (!origRec.isFinalized() || anonRec.isFinalized())
        continue;

      std::string origName = origRec.getName().str();
      fir::RecordType::TypeVector anonLenParams;
      size_t lpIdx = 0;
      for (const auto &[lpName, lpTy] : origRec.getLenParamList()) {
        std::string an = "lp" + std::to_string(lpIdx++);
        fieldNameMap_[origName + "::" + lpName] = an;
        anonLenParams.emplace_back(an, replacer.replace(lpTy));
      }
      fir::RecordType::TypeVector anonFields;
      size_t fIdx = 0;
      const auto refIt = referencedFields_.find(origName);
      bool canDropUnused =
          opts_.pruneUnusedRecordFields && !unsafeToDropFields_.count(origName);
      bool canStubUnused =
          opts_.pruneUnusedRecordFields && unsafeToDropFields_.count(origName);
      for (const auto &[fName, fTy] : origRec.getTypeList()) {
        bool isReferenced =
            (refIt != referencedFields_.end() && refIt->second.count(fName));
        if (canDropUnused && !isReferenced)
          continue;
        std::string an = "f" + std::to_string(fIdx++);
        fieldNameMap_[origName + "::" + fName] = an;
        if (canStubUnused && !isReferenced &&
            inspectFortranType(fTy).isDerivedType) {
          anonFields.emplace_back(an, mlir::IntegerType::get(ctx_, 8));
        } else {
          anonFields.emplace_back(an, replacer.replace(fTy));
        }
      }
      if (!anonRec.isFinalized()) {
        if (origRec.isPacked())
          anonRec.pack(true);
        if (origRec.isSequence())
          anonRec.setSequence(true);
        anonRec.finalize(anonLenParams, anonFields);
      }
    }
  }

  mlir::MLIRContext *ctx_;
  AnonymizeOptions opts_;
  size_t symCounter_ = 0;
  size_t varCounter_ = 0;
  size_t recCounter_ = 0;
  std::unordered_map<std::string, std::string> symMap_;
  std::unordered_map<std::string, std::string> varMap_;
  std::unordered_map<std::string, fir::RecordType> recMap_;
  std::deque<std::pair<fir::RecordType, fir::RecordType>> pendingRecords_;
  std::unordered_map<std::string, std::string> fieldNameMap_;
  std::unordered_map<std::string, std::set<std::string>> referencedFields_;
  std::set<std::string> unsafeToDropFields_;
};

} // namespace

void anonymizeModuleInPlace(mlir::ModuleOp mod, const AnonymizeOptions &opts) {
  ModuleAnonymizer anon(mod.getContext(), opts);
  anon.run(mod);
}

mlir::OwningOpRef<mlir::ModuleOp>
extractMinimalAnonymizedReproducer(mlir::func::FuncOp targetFn,
                                   const WholeProgram &wp,
                                   mlir::MLIRContext &anonCtx,
                                   const AnonymizeOptions &opts) {
  // Clone targetFn + minimal declaration stubs into a fresh ModuleOp on targetFn's context,
  // then anonymize in place! (Using targetFn's context avoids cross-context re-parse overhead
  // and guarantees identical dialect/type fidelity.)
  mlir::MLIRContext *ctx = targetFn.getContext();
  mlir::Location unkLoc = mlir::UnknownLoc::get(ctx);
  mlir::OwningOpRef<mlir::ModuleOp> repro(mlir::ModuleOp::create(unkLoc));
  mlir::OpBuilder b = mlir::OpBuilder::atBlockEnd(repro->getBody());

  // Collect all symbols referenced inside targetFn
  std::set<std::string> referencedFuncs;
  std::set<std::string> referencedGlobals;
  std::unordered_map<std::string, mlir::FunctionType> callSigHints;
  std::unordered_map<std::string, mlir::Type> globalTyHints;

  walkOpsIterative(targetFn.getOperation(), [&](mlir::Operation *op) {
    if (auto call = llvm::dyn_cast<fir::CallOp>(op)) {
      if (auto sym = call.getCalleeAttr()) {
        std::string s = sym.getRootReference().str();
        if (s != targetFn.getSymName()) {
          referencedFuncs.insert(s);
          callSigHints[s] = mlir::FunctionType::get(
              ctx, call.getArgs().getTypes(), call.getResultTypes());
        }
      }
    } else if (auto fcall = llvm::dyn_cast<mlir::func::CallOp>(op)) {
      std::string s = fcall.getCallee().str();
      if (s != targetFn.getSymName()) {
        referencedFuncs.insert(s);
        callSigHints[s] = mlir::FunctionType::get(
            ctx, fcall.getOperands().getTypes(), fcall.getResultTypes());
      }
    } else if (auto ao = llvm::dyn_cast<fir::AddrOfOp>(op)) {
      std::string s = ao.getSymbol().getRootReference().str();
      mlir::Type resTy = ao.getType();
      if (auto refTy = llvm::dyn_cast<fir::ReferenceType>(resTy))
        resTy = refTy.getEleTy();
      if (llvm::isa<mlir::FunctionType>(resTy)) {
        referencedFuncs.insert(s);
        callSigHints[s] = llvm::cast<mlir::FunctionType>(resTy);
      } else {
        referencedGlobals.insert(s);
        globalTyHints[s] = resTy;
      }
    }
  });

  // Clone the target function
  repro->push_back(targetFn.clone());

  // Emit minimal private declarations for referenced callees
  for (const std::string &fsym : referencedFuncs) {
    mlir::FunctionType fty;
    if (auto it = wp.funcBySymbol.find(fsym); it != wp.funcBySymbol.end()) {
      fty = it->second->funcOp.getFunctionType();
    } else if (auto hit = callSigHints.find(fsym); hit != callSigHints.end()) {
      fty = hit->second;
    } else {
      continue;
    }
    auto decl = mlir::func::FuncOp::create(b, unkLoc, fsym, fty);
    decl.setPrivate();
  }

  // Emit minimal declaration-only globals for referenced globals
  for (const std::string &gsym : referencedGlobals) {
    mlir::Type gty;
    bool isConst = false;
    if (auto it = wp.globalBySymbol.find(gsym); it != wp.globalBySymbol.end()) {
      fir::GlobalOp origG = it->second;
      gty = origG.getType();
      isConst = origG.getConstant().has_value();
    } else if (auto hit = globalTyHints.find(gsym); hit != globalTyHints.end()) {
      gty = hit->second;
    } else {
      continue;
    }
    fir::GlobalOp::create(b, unkLoc, gsym, isConst, /*isTarget=*/false, gty,
                          mlir::Attribute(), mlir::StringAttr(),
                          mlir::ArrayRef<mlir::NamedAttribute>{});
  }

  // Move into isolated `anonCtx` via in-memory MLIR bytecode round-trip so
  // fir::RecordType definitions (`T_0001`, ...) are 100% isolated per reproducer
  // without exponential textual type printing blowup on deeply nested OOP types!
  std::string rawSlice;
  {
    llvm::raw_string_ostream ros(rawSlice);
    if (mlir::failed(mlir::writeBytecodeToFile(*repro, ros))) {
      rawSlice.clear();
      repro->print(ros);
    }
  }
  auto isolatedMod =
      mlir::parseSourceString<mlir::ModuleOp>(rawSlice, &anonCtx);
  if (isolatedMod) {
    anonymizeModuleInPlace(*isolatedMod, opts);
    return isolatedMod;
  }

  anonymizeModuleInPlace(*repro, opts);
  return repro;
}

//===----------------------------------------------------------------------===//
// Standalone MLIR Pass `--fua-anonymize` for fua-opt Lit tests
//===----------------------------------------------------------------------===//

namespace {
struct FUAAnonymizePass
    : public mlir::PassWrapper<FUAAnonymizePass,
                               mlir::OperationPass<mlir::ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(FUAAnonymizePass)

  llvm::StringRef getArgument() const final { return "fua-anonymize"; }
  llvm::StringRef getDescription() const final {
    return "Alpha-rename and scrub all proprietary identifiers, paths, strings, and constants";
  }

  void runOnOperation() override { anonymizeModuleInPlace(getOperation()); }
};
} // namespace

void registerFUAAnonymizePass() {
  mlir::PassRegistration<FUAAnonymizePass>();
}

} // namespace fua
