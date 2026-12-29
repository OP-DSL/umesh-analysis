//===- AspectsReport.cpp - Shareable summary of codebase traits -----------===//

#include "FUA/Report/ReportEmitters.h"

#include "llvm/Support/Format.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <cmath>

namespace fua {

namespace {

struct Section {
  const char *key;
  const char *title;
  const char *note;
  const CodebaseAspects::Table *table;
};

std::vector<Section> sections(const CodebaseAspects &a) {
  return {
      {"remedies", "What conversion would take",
       "Source loops by the hardest thing in their way. `none`: OP2 loop as "
       "written. `automatic`: rewritten by the converter. `library_feature`: "
       "needs variable arity or arg-min. `check_data`: legal if "
       "a map is injective or an index shift harmless. `keep_outside`: "
       "order-dependent. `driver`: only calls other loops.",
       &a.remedies},
      {"blockers", "Diagnostics to solve, by combination",
       "Time is what becomes convertible once every code in the row is "
       "handled.",
       &a.blockers},
      {"loop_roles", "Loop roles", "", &a.loopRoles},
      {"data_access", "How mesh loops name their data",
       "References by storage form; time is that of the loops using the form.",
       &a.dataAccess},
      {"map_arity", "Map arity", "", &a.mapArity},
      {"code_style", "Code style", "", &a.codeStyle},
      {"mpi", "MPI call sites", "", &a.mpi},
      {"csr", "Loops over neighbours (kind -> verdict)", "", &a.csr},
      {"off_loop", "Set data used outside loops", "", &a.offLoop},
  };
}

std::vector<std::pair<std::string, CodebaseAspects::Share>>
ranked(const CodebaseAspects::Table &t) {
  std::vector<std::pair<std::string, CodebaseAspects::Share>> v(t.begin(),
                                                                t.end());
  std::stable_sort(v.begin(), v.end(), [](const auto &x, const auto &y) {
    if (x.second.selfNs != y.second.selfNs)
      return x.second.selfNs > y.second.selfNs;
    return x.second.count > y.second.count;
  });
  return v;
}

double percent(const CodebaseAspects &a, uint64_t ns) {
  return a.programNs ? 100.0 * static_cast<double>(ns) /
                           static_cast<double>(a.programNs)
                     : 0.0;
}

} // namespace

void emitAspectsJSON(const CodebaseAspects &a, llvm::raw_ostream &os) {
  llvm::json::OStream J(os, 2);
  J.object([&] {
    J.attribute("schema", "fua-aspects-1");
    J.attribute("has_profile", a.hasProfile);
    J.attributeObject("size", [&] {
      for (const auto &[k, v] : a.size)
        J.attribute(k, static_cast<int64_t>(v));
    });
    J.attributeObject("host_regions", [&] {
      for (const auto &[k, v] : a.hostRegions)
        J.attribute(k, static_cast<int64_t>(v));
    });
    for (const Section &s : sections(a))
      J.attributeArray(s.key, [&] {
        for (const auto &[k, v] : ranked(*s.table))
          J.object([&] {
            J.attribute("key", k);
            J.attribute("count", static_cast<int64_t>(v.count));
            if (a.hasProfile)
              J.attribute("time_pct",
                          std::round(percent(a, v.selfNs) * 100) / 100);
          });
      });
  });
  os << "\n";
}

void emitAspectsMarkdown(const CodebaseAspects &a, llvm::raw_ostream &os) {
  os << "# Codebase aspects\n\nCounts and percentages only: no names, paths "
        "or literals from the code.\n\n";
  os << "| Size | |\n|---|---:|\n";
  for (const auto &[k, v] : a.size)
    os << "| " << k << " | " << v << " |\n";
  for (const auto &[k, v] : a.hostRegions)
    os << "| " << k << " | " << v << " |\n";
  for (const Section &s : sections(a)) {
    if (s.table->empty())
      continue;
    bool timed = a.hasProfile &&
                 llvm::any_of(*s.table, [](const auto &e) {
                   return e.second.selfNs != 0;
                 });
    os << "\n## " << s.title << "\n\n";
    if (*s.note)
      os << s.note << "\n\n";
    os << (timed ? "| | Count | % of run time |\n|---|---:|---:|\n"
                 : "| | Count |\n|---|---:|\n");
    size_t rows = 0, restRows = 0;
    CodebaseAspects::Share rest;
    for (const auto &[k, v] : ranked(*s.table)) {
      if (++rows > 20) { // the JSON has them all
        ++restRows;
        rest.count += v.count;
        rest.selfNs += v.selfNs;
        continue;
      }
      os << "| " << k << " | " << v.count << " |";
      if (timed)
        os << llvm::format(" %.1f |", percent(a, v.selfNs));
      os << "\n";
    }
    if (restRows) {
      os << "| _" << restRows << " more rows_ | " << rest.count << " |";
      if (timed)
        os << llvm::format(" %.1f |", percent(a, rest.selfNs));
      os << "\n";
    }
  }
}

} // namespace fua
