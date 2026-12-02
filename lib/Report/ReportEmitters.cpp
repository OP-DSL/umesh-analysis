//===- ReportEmitters.cpp - JSON, Markdown, and Graphviz DOT reports ------===//

#include "FUA/Report/ReportEmitters.h"

#include "llvm/Support/JSON.h"

#include <algorithm>
#include <map>
#include <set>

namespace fua {

namespace {

std::string clsStr(mlir::op2map::LoopClassification c) {
  return mlir::op2map::stringifyLoopClassification(c).str();
}

std::string modeStr(mlir::op2map::AccessMode m) {
  return mlir::op2map::stringifyAccessMode(m).str();
}

std::string mapKindStr(mlir::op2map::MapKind k) {
  return mlir::op2map::stringifyMapKind(k).str();
}

std::string mdEscape(llvm::StringRef s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '|' || c == '`')
      out.push_back('\\');
    if (c == '\n' || c == '\r')
      out.push_back(' ');
    else
      out.push_back(c);
  }
  return out;
}

} // namespace

void emitJSONReport(const WholeProgram &wp,
                    const WholeProgramAnalysisResult &wpRes,
                    const MeshModel &model, llvm::raw_ostream &os) {
  llvm::json::OStream J(os, /*IndentSize=*/2);

  int unitsOk = 0, unitsFailed = 0;
  for (const auto &u : wp.units) {
    if (u.meta.status == "ok" && !u.parseFailed)
      unitsOk++;
    else
      unitsFailed++;
  }

  std::map<std::string, int> clsCounts;
  std::map<std::string, int> diagCounts;
  for (const auto &lp : model.loops) {
    clsCounts[clsStr(lp.classification)]++;
    for (const auto &iss : lp.issues)
      diagCounts[iss.code]++;
  }
  for (const auto &d : model.dats)
    for (const auto &iss : d.issues)
      diagCounts[iss.code]++;
  for (const auto &ola : model.offLoopAccesses)
    for (const auto &iss : ola.issues)
      diagCounts[iss.code]++;
  if (unitsFailed > 0)
    diagCounts[diag::E_FRONTEND_FLANG_ERROR] += unitsFailed;

  int scratchConflicts = 0;
  for (const auto &d : model.dats)
    if (d.scratchConflict)
      scratchConflicts++;

  J.object([&] {
    J.attribute("schema_version", 1);
    J.attribute("project_name", model.projectName);
    J.attribute("flang_version", wp.manifest.flangVersion);

    J.attributeObject("summary", [&] {
      J.attribute("units_total", static_cast<int64_t>(wp.units.size()));
      J.attribute("units_ok", unitsOk);
      J.attribute("units_failed", unitsFailed);
      J.attribute("defined_functions",
                  static_cast<int64_t>(wp.funcBySymbol.size()));
      J.attribute("handle_aliases_resolved",
                  static_cast<int64_t>(wpRes.storage.handleToStorageId.size()));
      J.attribute("sets", static_cast<int64_t>(model.sets.size()));
      J.attribute("maps", static_cast<int64_t>(model.maps.size()));
      J.attribute("dats", static_cast<int64_t>(model.dats.size()));
      J.attribute("scratch_conflicts", scratchConflicts);
      J.attribute("off_loop_accesses",
                  static_cast<int64_t>(model.offLoopAccesses.size()));
      J.attribute("loops_total", static_cast<int64_t>(model.loops.size()));
      J.attributeObject("loop_classifications", [&] {
        for (const auto &[k, v] : clsCounts)
          J.attribute(k, v);
      });
      J.attributeObject("diagnostic_histogram", [&] {
        for (const auto &[k, v] : diagCounts)
          J.attribute(k, v);
      });
    });

    J.attributeArray("failed_units", [&] {
      for (const auto &u : wp.units) {
        if (u.meta.status == "ok" && !u.parseFailed)
          continue;
        J.object([&] {
          J.attribute("unit_id", u.meta.unitId);
          J.attribute("rel_path", u.meta.relPath);
          J.attribute("code", diag::E_FRONTEND_FLANG_ERROR);
          J.attributeArray("sanitized_errors", [&] {
            for (const auto &e : u.meta.sanitizedErrors)
              J.value(e);
            if (u.parseFailed && !u.parseError.empty())
              J.value(u.parseError);
          });
        });
      }
    });

    J.attributeArray("sets", [&] {
      for (const auto &s : model.sets) {
        J.object([&] {
          J.attribute("sym_name", s.symName);
          J.attribute("display_name", s.displayName);
          J.attribute("extent_expr", s.extentExpr);
          J.attribute("parent_set", s.parentSetSym);
          J.attribute("subset_kind", s.subsetKind);
          J.attribute("is_dynamic", s.isDynamic);
          J.attribute("confidence", s.confidence);
          J.attribute("inferred_from", s.inferredFrom);
          J.attribute("dat_count", s.datCount);
          J.attribute("loop_count", s.loopCount);
        });
      }
    });

    J.attributeArray("maps", [&] {
      for (const auto &m : model.maps) {
        J.object([&] {
          J.attribute("sym_name", m.symName);
          J.attribute("display_name", m.displayName);
          J.attribute("storage_id", m.storageId);
          J.attribute("from_set", m.fromSetSym);
          J.attribute("to_set", m.toSetSym);
          J.attribute("arity", m.arity);
          J.attribute("kind", mapKindStr(m.kind));
          J.attribute("index_base", m.indexBase);
          J.attribute("layout", m.layout);
          J.attributeArray("issues", [&] {
            for (const auto &iss : m.issues) {
              J.object([&] {
                J.attribute("code", iss.code);
                J.attribute("severity", severityToString(iss.severity));
                J.attribute("detail", iss.detail);
              });
            }
          });
        });
      }
    });

    J.attributeArray("dats", [&] {
      for (const auto &d : model.dats) {
        J.object([&] {
          J.attribute("sym_name", d.symName);
          J.attribute("display_name", d.displayName);
          J.attribute("storage_id", d.storageId);
          J.attribute("set", d.setSym);
          J.attribute("element_type", d.elementTypeStr);
          J.attributeArray("per_entity_shape", [&] {
            for (int64_t x : d.perEntityShape)
              J.value(x);
          });
          J.attribute("storage_kind", d.storageKind);
          J.attribute("alias_group", d.aliasGroup);
          J.attribute("is_dynamic", d.isDynamic);
          J.attribute("scratch_conflict", d.scratchConflict);
          J.attributeArray("scratch_sets", [&] {
            for (const auto &ss : d.scratchSets)
              J.value(ss);
          });
          J.attributeArray("handle_aliases", [&] {
            for (const auto &ha : d.handleAliases)
              J.value(ha);
          });
          J.attributeArray("issues", [&] {
            for (const auto &iss : d.issues) {
              J.object([&] {
                J.attribute("code", iss.code);
                J.attribute("severity", severityToString(iss.severity));
                J.attribute("detail", iss.detail);
              });
            }
          });
        });
      }
    });

    J.attributeArray("loops", [&] {
      for (size_t i = 0; i < model.loops.size(); ++i) {
        const auto &lp = model.loops[i];
        std::string iterSet =
            i < model.loopIterationSetSym.size() ? model.loopIterationSetSym[i]
                                                 : "";
        J.object([&] {
          J.attribute("loop_id", lp.loopId);
          J.attribute("enclosing_func", lp.enclosingFuncDisplay);
          J.attribute("enclosing_func_sym", lp.enclosingFuncSym);
          J.attribute("call_context", lp.callContext);
          J.attribute("loop_kind", lp.loopKind);
          J.attribute("classification", clsStr(lp.classification));
          J.attribute("iteration_set", iterSet);
          J.attribute("bound_expr", lp.boundExprStr);
          J.attribute("source_loc", lp.sourceLoc);
          J.attributeArray("accesses", [&] {
            for (const auto &a : lp.accesses) {
              J.object([&] {
                J.attribute("target", a.targetName);
                J.attribute("target_key", a.targetKey);
                J.attribute("kind", a.targetKind);
                J.attribute("mode", modeStr(a.mode));
                J.attribute("indirection_depth", a.indirectionDepth);
                J.attributeArray("maps", [&] {
                  for (const auto &mn : a.mapChainNames)
                    J.value(mn);
                });
                J.attributeArray("map_cols", [&] {
                  for (int64_t c : a.mapCols)
                    J.value(c);
                });
                J.attribute("component_selector", a.componentSelector);
                J.attributeArray("callee_path", [&] {
                  for (const auto &cp : a.calleePath)
                    J.value(cp);
                });
              });
            }
          });
          J.attributeArray("issues", [&] {
            for (const auto &iss : lp.issues) {
              J.object([&] {
                J.attribute("code", iss.code);
                J.attribute("severity", severityToString(iss.severity));
                J.attribute("detail", iss.detail);
                J.attribute("op_kind", iss.opKind);
              });
            }
          });
        });
      }
    });

    J.attributeArray("off_loop_accesses", [&] {
      for (const auto &ola : model.offLoopAccesses) {
        J.object([&] {
          J.attribute("target_sym", ola.targetSym);
          J.attribute("target_name", ola.targetName);
          J.attribute("enclosing_func", ola.enclosingFuncDisplay);
          J.attribute("kind", ola.kind);
          J.attribute("mode", modeStr(ola.mode));
          J.attribute("detail", ola.detail);
          J.attribute("source_loc", ola.sourceLoc);
        });
      }
    });
  });
  os << "\n";
}

void emitMarkdownReport(const WholeProgram &wp,
                        const WholeProgramAnalysisResult &wpRes,
                        const MeshModel &model, llvm::raw_ostream &os) {
  int unitsOk = 0, unitsFailed = 0;
  for (const auto &u : wp.units) {
    if (u.meta.status == "ok" && !u.parseFailed)
      unitsOk++;
    else
      unitsFailed++;
  }

  std::map<std::string, int> clsCounts;
  std::map<std::string, int> diagCounts;
  for (const auto &lp : model.loops) {
    clsCounts[clsStr(lp.classification)]++;
    for (const auto &iss : lp.issues)
      diagCounts[iss.code]++;
  }
  for (const auto &d : model.dats)
    for (const auto &iss : d.issues)
      diagCounts[iss.code]++;

  int scratchConflicts = 0;
  for (const auto &d : model.dats)
    if (d.scratchConflict)
      scratchConflicts++;

  os << "# Unstructured-Mesh & OP2 Conformance Map: `" << model.projectName
     << "`\n\n";

  // 1. Executive Summary
  os << "## 1. Executive Summary\n\n";
  os << "| Metric | Count |\n|---|---:|\n";
  os << "| Translation units extracted | " << unitsOk << " / "
     << wp.units.size() << " (" << unitsFailed << " failed) |\n";
  os << "| Defined Fortran procedures | " << wp.funcBySymbol.size() << " |\n";
  os << "| Resolved pointer/handle aliases (`C_LOC`/`C_F_POINTER`) | "
     << wpRes.storage.handleToStorageId.size() << " |\n";
  os << "| Discovered Sets (incl. halo/subsets) | " << model.sets.size()
     << " |\n";
  os << "| Discovered Mappings | " << model.maps.size() << " |\n";
  os << "| Discovered Dats (fields on sets) | " << model.dats.size() << " ("
     << scratchConflicts << " scratch-set conflicts) |\n";
  os << "| Off-loop set-data accesses | " << model.offLoopAccesses.size()
     << " |\n";
  os << "| **Total Analyzed Loop Contexts** | **" << model.loops.size()
     << "** |\n";
  os << "| — `op2_conformant` | " << clsCounts["op2_conformant"] << " |\n";
  os << "| — `op2_near_miss` | " << clsCounts["op2_near_miss"] << " |\n";
  os << "| — `non_op2` | " << clsCounts["non_op2"] << " |\n";
  os << "| — `underdefined` | " << clsCounts["underdefined"] << " |\n";
  os << "| — `non_mesh` | " << clsCounts["non_mesh"] << " |\n\n";

  // 2. Mermaid Topology Diagram
  os << "## 2. Discovered Mesh Topology\n\n```mermaid\nflowchart LR\n";
  for (const auto &s : model.sets) {
    if (s.datCount == 0 && s.loopCount == 0 && s.parentSetSym.empty())
      continue;
    os << "  " << s.symName << "[\"" << s.displayName;
    if (s.isDynamic)
      os << " (dynamic)";
    os << " | dats:" << s.datCount << " loops:" << s.loopCount << "\"]\n";
  }
  for (const auto &s : model.sets) {
    if (!s.parentSetSym.empty())
      os << "  " << s.symName << " -. \"" << s.subsetKind << " subset\" .-> "
         << s.parentSetSym << "\n";
  }
  for (const auto &m : model.maps) {
    os << "  " << m.fromSetSym << " -- \"" << m.displayName << " (arity="
       << (m.arity > 0 ? std::to_string(m.arity) : "var") << ", "
       << mapKindStr(m.kind) << ")\" --> " << m.toSetSym << "\n";
  }
  os << "```\n\n";

  // 3. Sets & Maps
  os << "## 3. Discovered Sets & Halo/Subset Hierarchy\n\n";
  os << "| Set Symbol | Extent | Parent Set | Subset Kind | Dynamic | Dats | Loops | Confidence |\n";
  os << "|---|---|---|---|---|---:|---:|---|\n";
  for (const auto &s : model.sets) {
    os << "| `" << s.symName << "` | `" << mdEscape(s.extentExpr) << "` | "
       << (s.parentSetSym.empty() ? "-" : "`" + s.parentSetSym + "`") << " | "
       << (s.subsetKind.empty() ? "-" : s.subsetKind) << " | "
       << (s.isDynamic ? "yes" : "no") << " | " << s.datCount << " | "
       << s.loopCount << " | " << s.confidence << " |\n";
  }
  os << "\n## 4. Discovered Connectivity Mappings\n\n";
  os << "| Map | From Set | To Set | Arity | Kind | Layout | Notes |\n";
  os << "|---|---|---|---:|---|---|---|\n";
  for (const auto &m : model.maps) {
    std::string notes;
    for (const auto &iss : m.issues) {
      if (!notes.empty())
        notes += "; ";
      notes += iss.code;
    }
    os << "| `" << mdEscape(m.displayName) << "` | `" << m.fromSetSym << "` | `"
       << m.toSetSym << "` | "
       << (m.arity > 0 ? std::to_string(m.arity) : "dynamic") << " | `"
       << mapKindStr(m.kind) << "` | " << m.layout << " | "
       << (notes.empty() ? "-" : mdEscape(notes)) << " |\n";
  }

  // 5. Diagnostic Blockers Histogram
  os << "\n## 5. Top Diagnostic & Blocker Histogram\n\n";
  os << "| Diagnostic Code | Occurrences |\n|---|---:|\n";
  std::vector<std::pair<int, std::string>> ranked;
  for (const auto &[code, cnt] : diagCounts)
    ranked.emplace_back(cnt, code);
  std::sort(ranked.begin(), ranked.end(),
            [](const auto &a, const auto &b) { return a.first > b.first; });
  for (const auto &[cnt, code] : ranked)
    os << "| `" << code << "` | " << cnt << " |\n";

  // 6. Scratch Conflicts Watchlist
  os << "\n## 6. Scratch-Buffer Cross-Set Alias Conflicts\n\n";
  if (scratchConflicts == 0) {
    os << "_No cross-set scratch aliasing conflicts detected._\n";
  } else {
    os << "| Dat | Primary Set | Conflicting Sets | Handle Aliases |\n";
    os << "|---|---|---|---|\n";
    for (const auto &d : model.dats) {
      if (!d.scratchConflict)
        continue;
      std::string ss, ha;
      for (const auto &s : d.scratchSets)
        ss += (ss.empty() ? "" : ", ") + s;
      for (const auto &h : d.handleAliases)
        ha += (ha.empty() ? "" : ", ") + h;
      os << "| `" << mdEscape(d.displayName) << "` | `" << d.setSym << "` | `"
         << ss << "` | `" << ha << "` |\n";
    }
  }

  // 7. Key Near-Miss & Non-OP2 Loops (capped cleanly for readability)
  os << "\n## 7. Near-Miss & Non-OP2 Loops (Sample)\n\n";
  os << "| Procedure | Location | Class | Set | Diagnostic Codes |\n";
  os << "|---|---|---|---|---|\n";
  int shown = 0;
  for (size_t i = 0; i < model.loops.size() && shown < 80; ++i) {
    const auto &lp = model.loops[i];
    if (lp.classification != mlir::op2map::LoopClassification::op2_near_miss &&
        lp.classification != mlir::op2map::LoopClassification::non_op2 &&
        lp.classification != mlir::op2map::LoopClassification::underdefined)
      continue;
    std::string codes;
    std::set<std::string> uniqCodes;
    for (const auto &iss : lp.issues)
      if (uniqCodes.insert(iss.code).second)
        codes += (codes.empty() ? "" : ", ") + iss.code;
    std::string setSym =
        i < model.loopIterationSetSym.size() ? model.loopIterationSetSym[i] : "";
    os << "| `" << mdEscape(lp.enclosingFuncDisplay) << "` | `"
       << mdEscape(lp.sourceLoc) << "` | `" << clsStr(lp.classification)
       << "` | `" << (setSym.empty() ? "-" : setSym) << "` | `"
       << mdEscape(codes) << "` |\n";
    shown++;
  }

  // 8. Off-Loop Set-Data Accesses Summary
  os << "\n## 8. Off-Loop Set-Data Access Audit (Grouped by Kind)\n\n";
  std::map<std::string, int> olaCounts;
  for (const auto &ola : model.offLoopAccesses)
    olaCounts[ola.kind]++;
  os << "| Access Kind | Count |\n|---|---:|\n";
  for (const auto &[k, cnt] : olaCounts)
    os << "| `" << k << "` | " << cnt << " |\n";

  // 9. Frontend Extraction Failures
  if (unitsFailed > 0) {
    os << "\n## 9. Frontend Extraction Failures (Gracefully Isolated)\n\n";
    os << "| File | Sanitized Flang Diagnostics |\n|---|---|\n";
    for (const auto &u : wp.units) {
      if (u.meta.status == "ok" && !u.parseFailed)
        continue;
      std::string err;
      for (const auto &e : u.meta.sanitizedErrors)
        err += (err.empty() ? "" : "; ") + e;
      os << "| `" << mdEscape(u.meta.relPath) << "` | " << mdEscape(err)
         << " |\n";
    }
  }
}

void emitGraphvizDOT(const MeshModel &model, llvm::raw_ostream &os) {
  os << "digraph UnstructuredMesh {\n";
  os << "  rankdir=LR;\n";
  os << "  node [shape=box, style=rounded, fontname=\"Helvetica\"];\n";
  for (const auto &s : model.sets) {
    if (s.datCount == 0 && s.loopCount == 0 && s.parentSetSym.empty())
      continue;
    os << "  \"" << s.symName << "\" [label=\"" << s.displayName;
    if (s.isDynamic)
      os << " (dynamic)";
    os << "\\ndats=" << s.datCount << ", loops=" << s.loopCount << "\"";
    if (s.isDynamic)
      os << ", style=\"rounded,dashed\", color=\"#c0392b\"";
    os << "];\n";
  }
  for (const auto &s : model.sets) {
    if (!s.parentSetSym.empty()) {
      os << "  \"" << s.symName << "\" -> \"" << s.parentSetSym
         << "\" [style=dotted, label=\"" << s.subsetKind << "\"];\n";
    }
  }
  for (const auto &m : model.maps) {
    const char *color =
        m.kind == mlir::op2map::MapKind::fixed_arity ? "#2980b9"
        : m.kind == mlir::op2map::MapKind::permutation ? "#d35400"
                                                       : "#c0392b";
    os << "  \"" << m.fromSetSym << "\" -> \"" << m.toSetSym << "\" [label=\""
       << m.displayName << " (a="
       << (m.arity > 0 ? std::to_string(m.arity) : "var") << ", "
       << mapKindStr(m.kind) << ")\", color=\"" << color << "\"];\n";
  }
  os << "}\n";
}

} // namespace fua
