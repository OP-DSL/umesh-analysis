//===- ProjectManifest.cpp - Whole-program extracted HLFIR loader ---------===//

#include "FUA/Analysis/ProjectManifest.h"

#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/PrettyStackTrace.h"
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Parser/Parser.h"

#include <filesystem>
#include <map>
#include <set>

namespace fua {

static std::vector<std::string> jsonStringArray(const llvm::json::Object &obj,
                                                llvm::StringRef key) {
  std::vector<std::string> out;
  if (const auto *arr = obj.getArray(key)) {
    for (const auto &v : *arr) {
      if (auto s = v.getAsString())
        out.push_back(s->str());
    }
  }
  return out;
}

llvm::Expected<ProjectManifest> loadProjectManifest(llvm::StringRef jsonPath) {
  auto bufOrErr = llvm::MemoryBuffer::getFile(jsonPath);
  if (!bufOrErr)
    return llvm::createStringError(bufOrErr.getError(),
                                   "cannot read manifest '%s'",
                                   jsonPath.str().c_str());

  auto valOrErr = llvm::json::parse((*bufOrErr)->getBuffer());
  if (!valOrErr)
    return valOrErr.takeError();

  const auto *root = valOrErr->getAsObject();
  if (!root)
    return llvm::createStringError(std::errc::invalid_argument,
                                   "manifest root is not a JSON object");

  ProjectManifest m;
  if (auto v = root->getInteger("schema_version"))
    m.schemaVersion = static_cast<int>(*v);
  if (auto s = root->getString("project_name"))
    m.projectName = s->str();
  if (auto s = root->getString("flang_version"))
    m.flangVersion = s->str();
  if (auto s = root->getString("source_root"))
    m.sourceRoot = s->str();

  if (const auto *units = root->getArray("units")) {
    for (const auto &uVal : *units) {
      const auto *uObj = uVal.getAsObject();
      if (!uObj)
        continue;
      ManifestUnit u;
      if (auto s = uObj->getString("unit_id"))
        u.unitId = s->str();
      if (auto s = uObj->getString("source_path"))
        u.sourcePath = s->str();
      if (auto s = uObj->getString("rel_path"))
        u.relPath = s->str();
      if (auto s = uObj->getString("hlfir_path"))
        u.hlfirPath = s->str();
      if (auto s = uObj->getString("status"))
        u.status = s->str();
      u.modulesDefined = jsonStringArray(*uObj, "modules_defined");
      u.modulesUsed = jsonStringArray(*uObj, "modules_used");
      u.errorSummary = jsonStringArray(*uObj, "error_summary");
      u.sanitizedErrors = jsonStringArray(*uObj, "sanitized_errors");
      u.declaredNames = jsonStringArray(*uObj, "declared_names");
      m.units.push_back(std::move(u));
    }
  }

  if (const auto *stubs = root->getArray("external_stubs")) {
    for (const auto &sVal : *stubs) {
      const auto *sObj = sVal.getAsObject();
      if (!sObj)
        continue;
      ExternalStubInfo st;
      if (auto s = sObj->getString("module_name"))
        st.moduleName = s->str();
      if (auto s = sObj->getString("category"))
        st.category = s->str();
      if (auto s = sObj->getString("stub_source"))
        st.stubSource = s->str();
      m.externalStubs.push_back(std::move(st));
    }
  }

  return m;
}

static std::optional<int64_t> extractGlobalIntConstant(fir::GlobalOp g) {
  if (!g.getConstant())
    return std::nullopt;
  if (auto initVal = g.getInitVal()) {
    if (auto intAttr = llvm::dyn_cast<mlir::IntegerAttr>(*initVal))
      return tryGetInt64(intAttr);
  }
  if (!g.getRegion().empty()) {
    for (mlir::Operation &op : g.getRegion().front()) {
      if (auto hv = llvm::dyn_cast<fir::HasValueOp>(&op)) {
        return tryEvalConstInt(hv.getResval());
      }
    }
  }
  return std::nullopt;
}

// `call obj % method(...)` compiles to a dispatch on the type of `obj`. When
// the declared type and all its extensions bind the method to one procedure,
// replace it by a direct call, so that the analyses see the callee.
static void resolveDispatches(WholeProgram &wp) {
  std::map<std::string, std::map<std::string, std::string>> bindings;
  std::map<std::string, std::set<std::string>> children;
  for (LoadedUnit &lu : wp.units) {
    if (!lu.module)
      continue;
    for (auto info : lu.module->getOps<fir::TypeInfoOp>()) {
      std::string type = info.getSymName().str();
      if (auto parent = info.getParentType())
        if (auto rec = llvm::dyn_cast<fir::RecordType>(*parent))
          children[rec.getName().str()].insert(type);
      for (mlir::Region &region : info->getRegions())
        for (mlir::Block &blk : region)
          for (auto entry : blk.getOps<fir::DTEntryOp>())
            if (!entry->hasAttr("deferred"))
              bindings[type][entry.getMethod().str()] =
                  entry.getProc().getRootReference().str();
    }
  }
  for (LoadedUnit &lu : wp.units) {
    if (!lu.module)
      continue;
    llvm::SmallVector<fir::DispatchOp> dispatches;
    walkOpsIterative<fir::DispatchOp>(
        lu.module->getOperation(),
        [&](fir::DispatchOp d) { dispatches.push_back(d); });
    for (fir::DispatchOp d : dispatches) {
      std::string type =
          inspectFortranType(d.getObject().getType()).derivedTypeName;
      if (type.empty())
        continue;
      std::string method = d.getMethod().str();
      std::set<std::string> targets, seen;
      std::vector<std::string> work{type};
      while (!work.empty()) {
        std::string t = work.back();
        work.pop_back();
        if (!seen.insert(t).second)
          continue;
        auto bIt = bindings.find(t);
        if (bIt != bindings.end())
          if (auto mIt = bIt->second.find(method); mIt != bIt->second.end())
            targets.insert(mIt->second);
        if (auto cIt = children.find(t); cIt != children.end())
          work.insert(work.end(), cIt->second.begin(), cIt->second.end());
      }
      if (targets.size() != 1)
        continue;
      mlir::OpBuilder b(d);
      auto call = fir::CallOp::create(
          b, d.getLoc(),
          mlir::SymbolRefAttr::get(b.getContext(), *targets.begin()),
          llvm::SmallVector<mlir::Type>(d.getResultTypes()),
          llvm::SmallVector<mlir::Value>(d.getArgs()));
      d->replaceAllUsesWith(call->getResults());
      d->erase();
    }
  }
}

static void indexLoadedUnits(WholeProgram &wp) {
  for (const auto &st : wp.manifest.externalStubs) {
    wp.stubModuleCategory[st.moduleName] = st.category;
  }
  resolveDispatches(wp);

  for (size_t uIdx = 0; uIdx < wp.units.size(); ++uIdx) {
    auto &lu = wp.units[uIdx];
    if (!lu.module || lu.parseFailed)
      continue;

    llvm::PrettyStackTraceFormat traceUnit(
        "Indexing HLFIR unit %zu/%zu (%s)", uIdx + 1, wp.units.size(),
        lu.meta.unitId.c_str());

    for (fir::GlobalOp g : lu.module->getOps<fir::GlobalOp>()) {
      lu.globals.push_back(g);
      std::string sym = g.getSymName().str();
      bool isDef = g.getInitVal().has_value() || !g.getRegion().empty();
      auto it = wp.globalBySymbol.find(sym);
      if (it == wp.globalBySymbol.end() || isDef)
        wp.globalBySymbol[sym] = g;
      if (auto c = extractGlobalIntConstant(g))
        wp.globalIntConstants[sym] = *c;
    }

    size_t fnIdx = 0;
    for (mlir::func::FuncOp fn : lu.module->getOps<mlir::func::FuncOp>()) {
      ++fnIdx;
      if (fn.isDeclaration() || fn.getBlocks().empty())
        continue;
      llvm::PrettyStackTraceFormat traceFn(
          "Building FunctionInventory for function #%zu in unit %s", fnIdx,
          lu.meta.unitId.c_str());
      lu.functions.push_back(buildFunctionInventory(fn));
    }
  }

  // Populate pointer table after all vectors are stable.
  for (size_t uIdx = 0; uIdx < wp.units.size(); ++uIdx) {
    auto &lu = wp.units[uIdx];
    for (auto &fnInv : lu.functions) {
      wp.funcBySymbol[fnInv.symName] = &fnInv;
      wp.funcToUnitIdx[fnInv.symName] = uIdx;
    }
  }
}

llvm::Expected<WholeProgram>
loadWholeProgram(const ProjectManifest &manifest, mlir::MLIRContext &ctx) {
  WholeProgram wp;
  wp.manifest = manifest;
  wp.units.reserve(manifest.units.size());

  for (size_t uIdx = 0; uIdx < manifest.units.size(); ++uIdx) {
    const auto &u = manifest.units[uIdx];
    LoadedUnit lu;
    lu.meta = u;
    if (u.status == "ok" && !u.hlfirPath.empty()) {
      llvm::PrettyStackTraceFormat traceParse(
          "Parsing HLFIR MLIR unit %zu/%zu (%s)", uIdx + 1,
          manifest.units.size(), u.unitId.c_str());
      auto mod = mlir::parseSourceFile<mlir::ModuleOp>(u.hlfirPath, &ctx);
      if (!mod) {
        lu.parseFailed = true;
        lu.parseError = "MLIR parse failure on " + u.relPath;
      } else {
        lu.module = std::move(mod);
      }
    }
    wp.units.push_back(std::move(lu));
  }

  indexLoadedUnits(wp);
  return wp;
}

llvm::Expected<WholeProgram>
loadSingleFileProgram(llvm::StringRef mlirPath, mlir::MLIRContext &ctx) {
  WholeProgram wp;
  std::filesystem::path p(mlirPath.str());
  wp.manifest.projectName = p.stem().string();
  wp.manifest.sourceRoot = p.parent_path().string();

  ManifestUnit mu;
  mu.unitId = "tu_0001";
  mu.sourcePath = mlirPath.str();
  mu.relPath = p.filename().string();
  mu.hlfirPath = mlirPath.str();
  mu.status = "ok";
  wp.manifest.units.push_back(mu);

  LoadedUnit lu;
  lu.meta = mu;
  auto mod = mlir::parseSourceFile<mlir::ModuleOp>(mlirPath, &ctx);
  if (!mod)
    return llvm::createStringError(std::errc::invalid_argument,
                                   "cannot parse MLIR file '%s'",
                                   mlirPath.str().c_str());
  lu.module = std::move(mod);
  wp.units.push_back(std::move(lu));

  indexLoadedUnits(wp);
  return wp;
}

} // namespace fua
