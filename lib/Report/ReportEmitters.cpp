//===- ReportEmitters.cpp - JSON, Markdown, and Graphviz DOT reports ------===//

#include "FUA/Report/ReportEmitters.h"

#include "FUA/Analysis/ConversionAspects.h"

#include "llvm/Support/Format.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>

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

// Path of `file` relative to the project's source root, or `fallback` when it
// is outside the root or unknown. Differs from the unit for #include'd bodies.
std::string sourceRelPath(const WholeProgram &wp, const std::string &file,
                          const std::string &fallback) {
  if (file.empty() || wp.manifest.sourceRoot.empty())
    return fallback;
  namespace fs = std::filesystem;
  fs::path root = fs::path(wp.manifest.sourceRoot).lexically_normal();
  fs::path p(file);
  if (p.is_relative())
    p = root / fs::path(fallback).parent_path() / p;
  std::string rel = p.lexically_normal().lexically_relative(root).string();
  return rel.empty() || rel == "." || llvm::StringRef(rel).starts_with("..")
             ? fallback
             : rel;
}

} // namespace

void emitJSONReport(const WholeProgram &wp,
                    const WholeProgramAnalysisResult &wpRes,
                    const MeshModel &model, llvm::raw_ostream &os,
                    const RuntimeFusionResult *rtFusion) {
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
        std::string unitRelPath;
        if (auto uIt = wp.funcToUnitIdx.find(lp.enclosingFuncSym);
            uIt != wp.funcToUnitIdx.end() && uIt->second < wp.units.size())
          unitRelPath = wp.units[uIt->second].meta.relPath;
        J.object([&] {
          J.attribute("loop_id", lp.loopId);
          J.attribute("enclosing_func", lp.enclosingFuncDisplay);
          J.attribute("enclosing_func_sym", lp.enclosingFuncSym);
          J.attribute("call_context", lp.callContext);
          J.attribute("loop_kind", lp.loopKind);
          J.attribute("nest_role", lp.nestRole);
          if (!lp.parentLoopId.empty())
            J.attribute("parent_loop_id", lp.parentLoopId);
          J.attribute("classification", clsStr(lp.classification));
          J.attribute("remedy",
                      remedyName(remedyForLoop(
                          lp, rtFusion && rtFusion->loaded &&
                                      i < rtFusion->loopViews.size() &&
                                      rtFusion->loopViews[i]
                                  ? &*rtFusion->loopViews[i]
                                  : nullptr)));
          J.attribute("iteration_set", iterSet);
          J.attribute("bound_expr", lp.boundExprStr);
          J.attribute("source_loc", lp.sourceLoc);
          J.attribute("source_rel_path",
                      sourceRelPath(wp, lp.sourceFile, unitRelPath));
          J.attribute("source_line", static_cast<int64_t>(lp.sourceLine));
          J.attributeArray("accesses", [&] {
            for (const auto &a : lp.accesses) {
              bool isMap = model.mapByStorageId.count(a.targetKey) > 0;
              J.object([&] {
                J.attribute("target", a.targetName);
                J.attribute("target_key", a.targetKey);
                J.attribute("local_expr", a.localExpr);
                J.attribute("kind", a.targetKind);
                J.attribute("mode", modeStr(a.mode));
                J.attribute("indirection_depth", a.indirectionDepth);
                J.attribute("elem_bytes", a.elemBytes);
                J.attribute("rank", a.rank);
                J.attribute("is_integer", a.isInteger);
                J.attribute("is_allocatable", a.isAllocatable);
                J.attribute("is_pointer", a.isPointer);
                J.attribute("is_optional", a.isOptional);
                J.attribute("is_assumed_size", a.isAssumedSize);
                J.attribute("is_global", a.isGlobal);
                J.attribute("is_map", isMap);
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
          if (rtFusion && rtFusion->loaded && i < rtFusion->loopViews.size() &&
              rtFusion->loopViews[i].has_value()) {
            const auto &rv = *rtFusion->loopViews[i];
            J.attributeObject("runtime", [&] {
              J.attribute("exercised", rv.exercised);
              J.attribute("invocations", static_cast<int64_t>(rv.invocations));
              J.attribute("total_iters", static_cast<int64_t>(rv.totalIters));
              J.attribute("min_trip", rv.minTrip);
              J.attribute("max_trip", rv.maxTrip);
              J.attribute("wall_time_ms", rv.wallTimeMs);
              J.attribute("wall_time_pct", rv.wallTimePct);
              J.attribute("self_time_ms", rv.selfTimeMs);
              J.attributeArray("observed_bounds", [&] {
                for (const auto &b : rv.bounds) {
                  J.object([&] {
                    J.attribute("lb", b.lb);
                    J.attribute("ub", b.ub);
                    J.attribute("step", b.step);
                    J.attribute("trip", b.trip);
                    J.attribute("count", static_cast<int64_t>(b.count));
                  });
                }
              });
              J.attributeArray("call_contexts", [&] {
                for (const auto &c : rv.callContexts) {
                  J.object([&] {
                    J.attribute("invocations",
                                static_cast<int64_t>(c.invocations));
                    J.attribute("wall_time_ms",
                                static_cast<double>(c.wallNs) / 1.0e6);
                    J.attributeArray("stack", [&] {
                      for (const auto &fn : c.stack)
                        J.value(fn);
                    });
                  });
                }
              });
            });
          }
        });
      }
    });

    J.attributeArray("procedures", [&] {
      std::vector<std::string> syms;
      syms.reserve(wp.funcBySymbol.size());
      for (const auto &[sym, _] : wp.funcBySymbol)
        syms.push_back(sym);
      std::sort(syms.begin(), syms.end());
      for (const std::string &sym : syms) {
        const auto *inv = wp.funcBySymbol.at(sym);
        std::string relPath;
        if (auto uIt = wp.funcToUnitIdx.find(sym);
            uIt != wp.funcToUnitIdx.end() && uIt->second < wp.units.size())
          relPath = wp.units[uIt->second].meta.relPath;
        relPath = sourceRelPath(wp, inv->sourceFile, relPath);
        J.object([&] {
          J.attribute("sym_name", inv->symName);
          J.attribute("display_name", inv->displayName);
          J.attribute("rel_path", relPath);
          J.attribute("source_loc", inv->sourceLoc);
          J.attribute("source_line", static_cast<int64_t>(inv->sourceLine));
        });
      }
    });

    J.attributeArray("csr_loops", [&] {
      for (const auto &c : model.csrLoops) {
        std::string unitRel;
        if (auto it = wp.funcToUnitIdx.find(c.funcSym);
            it != wp.funcToUnitIdx.end())
          unitRel = wp.units[it->second].meta.relPath;
        J.object([&] {
          J.attribute("enclosing_func", c.funcDisplay);
          J.attribute("source_rel_path",
                      sourceRelPath(wp, c.sourceFile, unitRel));
          J.attribute("source_line", static_cast<int64_t>(c.outerLine));
          J.attribute("inner_line", static_cast<int64_t>(c.innerLine));
          J.attribute("row_form", c.rowForm);
          J.attribute("row_expr", c.rowExpr);
          J.attribute("col_expr", c.colExpr);
          J.attribute("entries", c.entries);
          J.attribute("kind", c.kind);
          if (!c.whyOther.empty())
            J.attribute("why_other", c.whyOther);
          J.attribute("verdict", c.verdict);
          J.attribute("order_guard", c.orderGuard);
          J.attribute("self_guard", c.selfGuard);
          J.attribute("needs_row_temp", c.needsRowTemp);
          J.attribute("evaluated", c.evaluated);
          if (!c.whyNotEvaluated.empty())
            J.attribute("why_not_evaluated", c.whyNotEvaluated);
          if (c.evaluated) {
            J.attribute("pair_symmetry", c.pairSymmetry);
            J.attribute("flops_per_entry", c.flopsPerEntry);
            J.attribute("flops_per_pair_general", c.flopsPerPairGeneral);
            J.attribute("flops_per_pair_if_values", c.flopsPerPairAssumed);
          }
          J.attributeArray("entry_arrays", [&] {
            for (const auto &e : c.entryArrays)
              J.object([&] {
                J.attribute("name", e.name);
                J.attribute("local_expr", e.localExpr);
                J.attribute("elem_bytes", e.elemBytes);
                J.attribute("assumed", e.assumed);
                if (!e.observed.empty())
                  J.attribute("observed", e.observed);
              });
          });
          if (c.exercised) {
            J.attribute("invocations", static_cast<int64_t>(c.invocations));
            J.attribute("self_time_ms", c.selfMs);
          }
          if (c.probe)
            J.attributeObject("probe", [&] {
              J.attribute("samples", c.probe->samples);
              J.attribute("rows", c.probe->rows);
              J.attribute("entries", c.probe->entries);
              J.attribute("min_row", c.probe->minRow);
              J.attribute("max_row", c.probe->maxRow);
              J.attribute("diagonal", c.probe->diagonal);
              J.attribute("external", c.probe->external);
              J.attribute("duplicates", c.probe->duplicates);
              J.attribute("unpaired", c.probe->unpaired);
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

    if (rtFusion && rtFusion->loaded) {
      J.attributeObject("runtime_profile", [&] {
        J.attribute("profile_path", rtFusion->profilePath);
        J.attribute("mpi_rank", rtFusion->mpiRank);
        J.attribute("interrupted_by_signal", rtFusion->interruptedBySignal);
        J.attribute("total_program_wall_ms",
                    static_cast<double>(rtFusion->totalProgramWallNs) / 1.0e6);
        J.attribute("total_tracked_loop_wall_ms",
                    static_cast<double>(rtFusion->totalTrackedLoopWallNs) /
                        1.0e6);
        J.attribute("matched_loops",
                    static_cast<int64_t>(rtFusion->matchedLoops));
        J.attribute("exercised_loops",
                    static_cast<int64_t>(rtFusion->exercisedLoops));
        J.attribute("unexercised_loops",
                    static_cast<int64_t>(rtFusion->unexercisedLoops));
        J.attribute("distinct_runtime_buffers",
                    static_cast<int64_t>(rtFusion->totalDistinctBuffers));

        J.attributeArray("alias_groups", [&] {
          for (const auto &g : rtFusion->aliasGroups) {
            J.object([&] {
              J.attribute("group_id", g.groupId);
              J.attribute("backing_bytes", static_cast<int64_t>(g.backingBytes));
              J.attribute("is_multi_shape_scratch", g.isMultiShapeScratch);
              J.attributeArray("members", [&] {
                for (const auto &m : g.members) {
                  J.object([&] {
                    J.attribute("target_key", m.targetKey);
                    J.attribute("target_name", m.targetName);
                    J.attribute("local_expr", m.localExpr);
                    J.attribute("enclosing_func", m.enclosingFunc);
                    J.attribute("relation", m.relation);
                    J.attribute("offset_bytes",
                                static_cast<int64_t>(m.offsetBytes));
                    J.attribute("elem_bytes", m.elemBytes);
                    J.attribute("hits", static_cast<int64_t>(m.hits));
                    J.attributeArray("observed_dims", [&] {
                      for (int64_t d : m.observedDims)
                        J.value(d);
                    });
                  });
                }
              });
            });
          }
        });

        J.attributeObject("time_coverage", [&] {
          const auto &cov = rtFusion->coverage;
          J.attribute("program_ms", static_cast<double>(cov.programNs) / 1e6);
          J.attribute("outside_loops_ms",
                      static_cast<double>(cov.outsideLoopsNs) / 1e6);
          J.attribute("unattributed_ms",
                      static_cast<double>(cov.unattributedNs) / 1e6);
          J.attributeArray("buckets", [&] {
            for (const auto &b : cov.buckets)
              J.object([&] {
                J.attribute("class", b.name);
                J.attribute("self_ms", static_cast<double>(b.selfNs) / 1e6);
                J.attribute("loops", static_cast<int64_t>(b.loops));
              });
          });
        });

        J.attributeArray("multi_instance_arrays", [&] {
          for (const auto &mi : rtFusion->multiInstanceArrays) {
            J.object([&] {
              J.attribute("target_key", mi.targetKey);
              J.attribute("target_name", mi.targetName);
              J.attribute("distinct_addresses",
                          static_cast<int64_t>(mi.distinctAddresses));
              J.attributeArray("distinct_entity_sizes", [&] {
                for (int64_t s : mi.distinctEntitySizes)
                  J.value(s);
              });
            });
          }
        });

        J.attributeArray("set_equivalences", [&] {
          for (const auto &eq : rtFusion->setEquivalences) {
            J.object([&] {
              J.attribute("group_id", eq.groupId);
              J.attributeArray("observed_sizes", [&] {
                for (int64_t s : eq.observedSizes)
                  J.value(s);
              });
              J.attributeArray("set_syms", [&] {
                for (const auto &s : eq.setSyms)
                  J.value(s);
              });
              J.attributeArray("extent_labels", [&] {
                for (const auto &e : eq.extentLabels)
                  J.value(e);
              });
              J.attributeArray("loop_ids", [&] {
                for (const auto &l : eq.loopIds)
                  J.value(l);
              });
              J.attributeArray("array_names", [&] {
                for (const auto &a : eq.arrayNames)
                  J.value(a);
              });
            });
          }
        });

        J.attributeArray("map_observations", [&] {
          for (const auto &mo : rtFusion->mapObservations) {
            J.object([&] {
              J.attribute("target_key", mo.targetKey);
              J.attribute("target_name", mo.targetName);
              J.attribute("loop_id", mo.loopId);
              J.attribute("rank", mo.probe.rank);
              J.attribute("count", mo.probe.count);
              J.attribute("min_val", mo.probe.minVal);
              J.attribute("max_val", mo.probe.maxVal);
              J.attribute("has_negative", mo.probe.hasNegative);
              J.attribute("has_zero", mo.probe.hasZero);
              J.attribute("all_unique", mo.probe.allUnique);
              J.attribute("is_permutation", mo.probe.isPermutation);
              J.attributeArray("matching_target_sets", [&] {
                for (const auto &s : mo.matchingTargetSets)
                  J.value(s);
              });
            });
          }
        });
      });
    }
  });
  os << "\n";
}

void emitMarkdownReport(const WholeProgram &wp,
                        const WholeProgramAnalysisResult &wpRes,
                        const MeshModel &model, llvm::raw_ostream &os,
                        const RuntimeFusionResult *rtFusion) {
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

  // 10. Runtime Execution Profile & Dynamic Equivalence Fusion
  if (rtFusion && rtFusion->loaded) {
    os << "\n## 10. Runtime Execution Profile & Dynamic Equivalence\n\n";
    os << "| Metric | Value |\n|---|---:|\n";
    os << "| MPI rank sampled | " << rtFusion->mpiRank << " |\n";
    if (rtFusion->interruptedBySignal != 0) {
      os << "| Termination | Interrupted by signal "
         << rtFusion->interruptedBySignal << " (partial run snapshot) |\n";
    }
    os << "| Program wall time (ms) | "
       << llvm::format("%.2f",
                       static_cast<double>(rtFusion->totalProgramWallNs) / 1.0e6)
       << " |\n";
    os << "| Tracked loop wall time (ms) | "
       << llvm::format("%.2f",
                       static_cast<double>(rtFusion->totalTrackedLoopWallNs) /
                           1.0e6)
       << " |\n";
    os << "| Instrumented loops matched | " << rtFusion->matchedLoops << " |\n";
    os << "| **Exercised loops** | **" << rtFusion->exercisedLoops << "** |\n";
    os << "| Unexercised (cold/dead for this run) | "
       << rtFusion->unexercisedLoops << " |\n";
    os << "| Distinct runtime buffers observed | "
       << rtFusion->totalDistinctBuffers << " |\n";
    os << "| Runtime array alias groups | " << rtFusion->aliasGroups.size()
       << " |\n";
    os << "| Runtime set size equivalences | "
       << rtFusion->setEquivalences.size() << " |\n";

    // Hot exercised loops ranked by wall time
    std::vector<size_t> hotIdxs;
    for (size_t i = 0; i < model.loops.size(); ++i) {
      if (i < rtFusion->loopViews.size() && rtFusion->loopViews[i] &&
          rtFusion->loopViews[i]->exercised)
        hotIdxs.push_back(i);
    }
    std::sort(hotIdxs.begin(), hotIdxs.end(), [&](size_t a, size_t b) {
      return rtFusion->loopViews[a]->selfTimeMs >
             rtFusion->loopViews[b]->selfTimeMs;
    });
    // One row per source loop, whatever the number of call contexts.
    {
      std::set<size_t> seenSource;
      std::vector<size_t> unique;
      for (size_t i : hotIdxs)
        if (seenSource.insert(rtFusion->loopViews[i]->profileIndex).second)
          unique.push_back(i);
      hotIdxs = std::move(unique);
    }

    os << "\n### 10.1 Hot Exercised Loops (Ranked by Exclusive Time)\n\n";
    if (hotIdxs.empty()) {
      os << "_No instrumented loops were executed in this run._\n";
    } else {
      os << "| Procedure | Location | Class | Calls | Trip Range | Self (ms) | % of program |\n";
      os << "|---|---|---|---:|---:|---:|---:|\n";
      size_t limit = std::min<size_t>(50, hotIdxs.size());
      for (size_t k = 0; k < limit; ++k) {
        size_t i = hotIdxs[k];
        const auto &lp = model.loops[i];
        const auto &rv = *rtFusion->loopViews[i];
        std::string tripStr = rv.minTrip == rv.maxTrip
                                  ? std::to_string(rv.maxTrip)
                                  : (std::to_string(rv.minTrip) + ".." +
                                     std::to_string(rv.maxTrip));
        os << "| `" << mdEscape(lp.enclosingFuncDisplay) << "` | `"
           << mdEscape(lp.sourceLoc) << "` | `" << clsStr(lp.classification)
           << "` | " << rv.invocations << " | " << tripStr << " | "
           << llvm::format("%.3f", rv.selfTimeMs) << " | "
           << llvm::format("%.1f%%",
                           rtFusion->totalProgramWallNs
                               ? 1.0e8 * rv.selfTimeMs /
                                     static_cast<double>(
                                         rtFusion->totalProgramWallNs)
                               : 0.0)
           << " |\n";
      }
    }

    // Time-weighted coverage
    {
      const auto &cov = rtFusion->coverage;
      auto pct = [&](uint64_t ns) {
        return cov.programNs ? 100.0 * static_cast<double>(ns) /
                                   static_cast<double>(cov.programNs)
                             : 0.0;
      };
      os << "\n### 10.1b Where the Time Goes (exclusive time)\n\n";
      os << "| Class | Source loops | Time (ms) | % of program |\n"
            "|---|---:|---:|---:|\n";
      auto row = [&](llvm::StringRef name, const std::string &loops,
                     uint64_t ns) {
        os << "| " << name << " | " << loops << " | "
           << llvm::format("%.1f", static_cast<double>(ns) / 1e6) << " | "
           << llvm::format("%.1f", pct(ns)) << " |\n";
      };
      for (const auto &b : cov.buckets)
        row(b.name, std::to_string(b.loops), b.selfNs);
      row("outside loops, in instrumented procedures", "-", cov.outsideLoopsNs);
      row("not instrumented", "-", cov.unattributedNs);
    }

    // Runtime array pointer/interval alias groups
    os << "\n### 10.2 Runtime Array & Pointer Alias Equivalence Groups\n\n";
    if (rtFusion->aliasGroups.empty()) {
      os << "_No cross-variable pointer/slice aliases detected among exercised loops._\n";
    } else {
      os << "| Group | Backing Bytes | Scratch? | Aliased Members (func::expr @ offset) |\n";
      os << "|---|---:|---|---|\n";
      for (const auto &g : rtFusion->aliasGroups) {
        std::string mstr;
        for (const auto &m : g.members) {
          if (!mstr.empty())
            mstr += "; ";
          mstr += m.enclosingFunc + "::" + m.localExpr;
          if (m.offsetBytes > 0)
            mstr += " [+" + std::to_string(m.offsetBytes) + "B]";
          if (!m.observedDims.empty()) {
            mstr += " (";
            for (size_t d = 0; d < m.observedDims.size(); ++d) {
              if (d > 0)
                mstr += "x";
              mstr += std::to_string(m.observedDims[d]);
            }
            mstr += ")";
          }
        }
        os << "| `" << g.groupId << "` | " << g.backingBytes << " | "
           << (g.isMultiShapeScratch ? "**YES**" : "no") << " | `"
           << mdEscape(mstr) << "` |\n";
      }
    }

    // Multi-instance arrays (multigrid / multi-block)
    if (!rtFusion->multiInstanceArrays.empty()) {
      os << "\n### 10.3 Multi-Instance Arrays (Multigrid / Multi-Block)\n\n";
      os << "| Array | Distinct Base Addresses | Observed Entity Sizes |\n";
      os << "|---|---:|---|\n";
      for (const auto &mi : rtFusion->multiInstanceArrays) {
        std::string szStr;
        for (int64_t s : mi.distinctEntitySizes)
          szStr += (szStr.empty() ? "" : ", ") + std::to_string(s);
        os << "| `" << mdEscape(mi.targetName) << "` | "
           << mi.distinctAddresses << " | `" << szStr << "` |\n";
      }
    }

    // Runtime set size equivalences
    os << "\n### 10.4 Runtime Set Size Equivalence Groups\n\n";
    if (rtFusion->setEquivalences.empty()) {
      os << "_No mesh-scale runtime trip counts or array entity extents observed._\n";
    } else {
      os << "| Group | Observed Sizes | Static Sets | Extent Expressions | Loops | Arrays |\n";
      os << "|---|---|---|---|---:|---|\n";
      for (const auto &eq : rtFusion->setEquivalences) {
        auto joinVec = [](const std::vector<std::string> &v, size_t maxShow) {
          std::string s;
          for (size_t idx = 0; idx < v.size() && idx < maxShow; ++idx)
            s += (s.empty() ? "" : ", ") + v[idx];
          if (v.size() > maxShow)
            s += ", ... (+" + std::to_string(v.size() - maxShow) + ")";
          return s.empty() ? std::string("-") : s;
        };
        std::string szStr;
        for (int64_t s : eq.observedSizes)
          szStr += (szStr.empty() ? "" : ", ") + std::to_string(s);
        os << "| `" << eq.groupId << "` | `" << szStr << "` | `"
           << mdEscape(joinVec(eq.setSyms, 6)) << "` | `"
           << mdEscape(joinVec(eq.extentLabels, 6)) << "` | "
           << eq.loopIds.size() << " | `"
           << mdEscape(joinVec(eq.arrayNames, 8)) << "` |\n";
      }
    }

    // Empirical map probes
    if (!rtFusion->mapObservations.empty()) {
      os << "\n### 10.5 Empirical Integer Map Probes (One-Shot)\n\n";
      os << "| Map | Rank | Count | Min..Max | Negative? | Permutation? | Matching Target Sets |\n";
      os << "|---|---:|---:|---|---|---|---|---|\n";
      for (const auto &mo : rtFusion->mapObservations) {
        std::string ts;
        for (const auto &s : mo.matchingTargetSets)
          ts += (ts.empty() ? "" : ", ") + s;
        os << "| `" << mdEscape(mo.targetName) << "` | " << mo.probe.rank
           << " | " << mo.probe.count << " | `" << mo.probe.minVal << ".."
           << mo.probe.maxVal << "` | "
           << (mo.probe.hasNegative ? "yes" : "no") << " | "
           << (mo.probe.isPermutation ? "**yes (bijection)**"
               : mo.probe.allUnique   ? "unique"
                                      : "no")
           << " | `" << (ts.empty() ? "-" : mdEscape(ts)) << "` |\n";
      }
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
