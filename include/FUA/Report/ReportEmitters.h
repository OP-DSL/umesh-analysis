//===- ReportEmitters.h - JSON, Markdown, and Graphviz DOT reports -*- C++ -*-===//

#ifndef FUA_REPORT_REPORTEMITTERS_H
#define FUA_REPORT_REPORTEMITTERS_H

#include "FUA/Analysis/ConversionAspects.h"
#include "FUA/Analysis/MeshDiscovery.h"
#include "FUA/Analysis/RuntimeProfile.h"
#include "llvm/Support/raw_ostream.h"

namespace fua {

void emitJSONReport(const WholeProgram &wp,
                    const WholeProgramAnalysisResult &wpRes,
                    const MeshModel &model, llvm::raw_ostream &os,
                    const RuntimeFusionResult *rtFusion = nullptr);

void emitMarkdownReport(const WholeProgram &wp,
                        const WholeProgramAnalysisResult &wpRes,
                        const MeshModel &model, llvm::raw_ostream &os,
                        const RuntimeFusionResult *rtFusion = nullptr);

// Names-free summary of the code's traits; see ConversionAspects.h.
void emitAspectsJSON(const CodebaseAspects &aspects, llvm::raw_ostream &os);
void emitAspectsMarkdown(const CodebaseAspects &aspects,
                         llvm::raw_ostream &os);

void emitGraphvizDOT(const MeshModel &model, llvm::raw_ostream &os);

} // namespace fua

#endif // FUA_REPORT_REPORTEMITTERS_H
