#pragma once
/// @file

#include "donner/script/ScriptLimits.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::editor {

/// Parse options for editor documents. The editor round-trips user content, so
/// the parser must PRESERVE user / `data-*` attributes in the DOM rather than
/// dropping them - editor features read them back via `getAttribute` (e.g.
/// `IsLocked` reads `data-donner-locked`), and a save must not silently lose the
/// user's own attributes. This matches the library default; the explicit
/// assignment below pins the requirement so a future default change cannot
/// silently break authoring. Every editor-side parse (document load, structural
/// replace, clipboard validation) uses this.
///
/// Scripts do not run, because they would change the user's file, and undo would have to replay
/// them.
inline svg::parser::SVGParser::Options EditorParseOptions() {
  svg::parser::SVGParser::Options options;
  options.disableUserAttributes = false;
  options.runScripts = false;
  return options;
}

/// Parse options for the copy of the document that Preview plays and then throws away. Its scripts
/// run, if Donner was built with scripting. Never save this copy.
///
/// @param scriptLimits What the scripts can use.
inline svg::parser::SVGParser::Options PreviewCopyParseOptions(
    const script::ScriptLimits& scriptLimits) {
  svg::parser::SVGParser::Options options = EditorParseOptions();
  options.runScripts = true;
  options.scriptLimits = scriptLimits;
  return options;
}

}  // namespace donner::editor
