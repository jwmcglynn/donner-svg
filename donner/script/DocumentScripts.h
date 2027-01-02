#pragma once
/// @file
/// The `:document_scripts` target links one of two implementations: DocumentScripts.cc, or, in a
/// build with `//donner/script:scripting=false`, NoDocumentScripts.cc, which does nothing. It links
/// no part of the script engine.

#include <functional>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/script/ScriptLimits.h"
#include "donner/svg/SVGDocument.h"

namespace donner::script {

/// Adds the lines to a range of the source. Returns it unchanged if the text is not known.
using AddLineNumbers = std::function<SourceRange(SourceRange)>;

/**
 * Start an engine for a document that was just parsed. Runs its `<script>` elements in the order of
 * the document, and then sends the event `load` to the root element. After that, the document runs
 * its event attributes, listeners and timers.
 *
 * In WebAssembly, nothing runs if the thread has too little free stack. Then \p warnings gets the
 * error of \ref ScriptEngine::CheckStack.
 *
 * @param document The document, which must not run scripts yet.
 * @param limits What the scripts can use.
 * @param addLineNumbers Finds the lines of the scripts for error messages. If the text is not
 * known, the messages count the lines from the start of the code.
 * @param warnings Gets the errors of the scripts, and a warning for each script that is not
 *     supported. Their \ref ParseDiagnostic::kind says if all scripts ended. It gets that
 *     one even if its limits are reached.
 */
void RunDocumentScripts(svg::SVGDocument& document, const ScriptLimits& limits,
                        const AddLineNumbers& addLineNumbers, ParseWarningSink& warnings);

}  // namespace donner::script
