//===- DomainHints.cpp - Lightweight YAML parser for mesh_hints.yaml ------===//

#include "FUA/Analysis/DomainHints.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"

namespace fua {

static std::string toLowerTrim(llvm::StringRef s) {
  s = s.trim();
  if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                        (s.front() == '\'' && s.back() == '\'')))
    s = s.drop_front().drop_back();
  return s.lower();
}

bool DomainHints::isPermutationHint(llvm::StringRef name) const {
  return permutationMaps.count(name.lower()) > 0;
}

bool DomainHints::isHaloRoutineHint(llvm::StringRef name) const {
  std::string low = name.lower();
  for (const auto &h : haloRoutines)
    if (low.find(h) != std::string::npos)
      return true;
  return false;
}

bool DomainHints::isIORoutineHint(llvm::StringRef name) const {
  std::string low = name.lower();
  for (const auto &h : ioRoutines)
    if (low.find(h) != std::string::npos)
      return true;
  return false;
}

bool DomainHints::isNonMeshModuleHint(llvm::StringRef name) const {
  std::string low = name.lower();
  for (const auto &h : nonMeshModules)
    if (low.find(h) != std::string::npos)
      return true;
  return false;
}

llvm::Expected<DomainHints> loadDomainHints(llvm::StringRef yamlPath) {
  DomainHints hints;
  if (yamlPath.empty())
    return hints;

  auto bufOrErr = llvm::MemoryBuffer::getFile(yamlPath);
  if (!bufOrErr)
    return llvm::createStringError(bufOrErr.getError(),
                                   "cannot read hints file '%s'",
                                   yamlPath.str().c_str());

  llvm::SmallVector<llvm::StringRef> lines;
  (*bufOrErr)->getBuffer().split(lines, '\n');

  std::string section;
  for (llvm::StringRef raw : lines) {
    auto hash = raw.find('#');
    if (hash != llvm::StringRef::npos)
      raw = raw.take_front(hash);
    llvm::StringRef trimmed = raw.trim();
    if (trimmed.empty())
      continue;

    // Top-level section header (indent == 0, ends with ':')
    if (!raw.starts_with(" ") && !raw.starts_with("\t") &&
        trimmed.ends_with(":")) {
      section = trimmed.drop_back().trim().lower();
      continue;
    }

    if (trimmed.starts_with("-")) {
      llvm::StringRef item = trimmed.drop_front().trim();
      if (section == "permutations") {
        hints.permutationMaps.insert(toLowerTrim(item));
      } else if (section == "halo_routines") {
        hints.haloRoutines.insert(toLowerTrim(item));
      } else if (section == "io_routines") {
        hints.ioRoutines.insert(toLowerTrim(item));
      } else if (section == "non_mesh_modules") {
        hints.nonMeshModules.insert(toLowerTrim(item));
      } else if (section == "subsets") {
        // Format: "- nel <= nel2 (owned)" or "- nel:nel2:owned"
        auto lePos = item.find("<=");
        if (lePos != llvm::StringRef::npos) {
          SubsetRelationHint rel;
          rel.subsetExtent = toLowerTrim(item.take_front(lePos));
          llvm::StringRef rhs = item.drop_front(lePos + 2).trim();
          auto lp = rhs.find('(');
          if (lp != llvm::StringRef::npos) {
            rel.supersetExtent = toLowerTrim(rhs.take_front(lp));
            auto rp = rhs.find(')', lp);
            rel.subsetKind = toLowerTrim(
                rhs.slice(lp + 1, rp == llvm::StringRef::npos ? rhs.size() : rp));
          } else {
            rel.supersetExtent = toLowerTrim(rhs);
            rel.subsetKind = "subset";
          }
          hints.subsets.push_back(std::move(rel));
        }
      } else if (section == "sets") {
        // Format: "- cells: nel, nel1, nel2" or "- components (dynamic): ncp, mcp"
        auto colon = item.find(':');
        if (colon != llvm::StringRef::npos) {
          SetHint sh;
          llvm::StringRef lhs = item.take_front(colon).trim();
          if (lhs.lower().find("dynamic") != std::string::npos) {
            sh.isDynamic = true;
            auto lp = lhs.find('(');
            if (lp != llvm::StringRef::npos)
              lhs = lhs.take_front(lp).trim();
          }
          sh.canonicalName = toLowerTrim(lhs);
          llvm::SmallVector<llvm::StringRef> parts;
          item.drop_front(colon + 1).split(parts, ',');
          for (llvm::StringRef p : parts) {
            std::string tok = toLowerTrim(p);
            if (!tok.empty())
              sh.extentAliases.push_back(tok);
          }
          hints.sets.push_back(std::move(sh));
        }
      }
    }
  }

  return hints;
}

} // namespace fua
