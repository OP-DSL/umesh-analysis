//===- StorageIdentity.h - Whole-program storage, alias & C_LOC resolver -*- C++ -*-===//

#ifndef FUA_ANALYSIS_STORAGEIDENTITY_H
#define FUA_ANALYSIS_STORAGEIDENTITY_H

#include "FUA/Analysis/ProjectManifest.h"
#include "FUA/Analysis/SymbolicExpr.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fua {

struct ReallocSite {
  std::string enclosingFunc;
  std::string sourceLoc;
  std::string kind; // "allocate" | "move_alloc" | "deallocate" | "c_f_pointer_rebind"
};

struct StorageObject {
  std::string id;          // canonical unique key, e.g. "global:_QMdata_modEelpressure"
  std::string displayName; // e.g. "elpressure"
  std::string storageKind; // "module_global" | "derived_component" | "handle_slot" | "local_alloc"
  std::string aliasGroup;  // shared ID if multiple aliases/handles map to same backing storage
  mlir::Type elementType;
  int allocatedRank = 0;
  std::vector<ExprPtr> allocatedExtents; // e.g. [4, sizes%nel2] or [sizes%nnd2]
  bool isDynamic = false;                // true if reallocated via MOVE_ALLOC / repeated ALLOCATE
  std::vector<std::string> handleAliases; // e.g. "data_t[3]%raddr"
  std::vector<ReallocSite> lifecycleSites;

  // Observed bindings at kernel call sites (used to detect cross-set scratch reuse!)
  struct ObservedBinding {
    std::string calleeDisplay;
    std::string activeExtentKey;
    std::string activeExtentName;
    std::vector<int64_t> activeShape;
    std::string sourceLoc;
  };
  std::vector<ObservedBinding> observedBindings;
};

struct PointerBindSummary {
  int srcArrayParamIdx = -1;
  int dstHandleParamIdx = -1;
  std::string dstFieldName; // e.g. "raddr", "iaddr", "zaddr" (empty if direct ptr arg)
  int dimsParamIdx = -1;    // optional array-of-dims arg (like BookLeaf's `idims`)
  bool doesAllocate = false;
  bool doesMoveAlloc = false;
};

struct HandleAccessKey {
  std::string recordTypeName; // e.g. "_QMdataapi_types_modTdata_t"
  int64_t constantIndex = -1; // e.g. 3 (1-based)
  std::string fieldName;      // e.g. "raddr"
  std::string toKey() const {
    return "handle:" + recordTypeName + "[" + std::to_string(constantIndex) +
           "]%" + fieldName;
  }
};

struct StorageRegistry {
  std::unordered_map<std::string, StorageObject> objects;
  // Map handle key (e.g. "handle:_QMdataapi_types_modTdata_t[3]%raddr") -> StorageObject::id
  std::unordered_map<std::string, std::string> handleToStorageId;
  // Pointer-binding helper summaries per function symbol
  std::unordered_map<std::string, PointerBindSummary> pointerBindHelpers;

  StorageObject &getOrCreate(const std::string &id,
                             const std::string &displayName,
                             const std::string &storageKind);

  const StorageObject *lookup(const std::string &id) const;
  const StorageObject *lookupHandle(const HandleAccessKey &hk) const;
};

// Inspect a value passed at a call site or accessed in a function to see if it is
// a constant-indexed handle-table field like `dh(const_id)%raddr`.
std::optional<HandleAccessKey>
extractHandleTableAccess(mlir::Value v, const WholeProgram &wp);

// Inspect a value to see if it is a derived-type array component like `hydro%kappareg`.
std::optional<std::pair<std::string, std::string>>
extractDerivedComponentArray(mlir::Value v, const FunctionInventory &inv);

// Run whole-program StorageIdentityAnalysis over `wp`.
StorageRegistry runStorageIdentityAnalysis(const WholeProgram &wp);

} // namespace fua

#endif // FUA_ANALYSIS_STORAGEIDENTITY_H
