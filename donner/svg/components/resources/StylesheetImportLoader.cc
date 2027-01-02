#include "donner/svg/components/resources/StylesheetImportLoader.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/StringUtils.h"
#include "donner/base/Utf8.h"
#include "donner/base/Utils.h"
#include "donner/base/encoding/UrlDecode.h"
#include "donner/css/parser/StylesheetParser.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/resources/FontSourceSupport.h"
#include "donner/svg/resources/UrlReference.h"

#if defined(__clang__) && defined(__APPLE__) && defined(__OPTIMIZE__)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && \
    !__has_feature(undefined_behavior_sanitizer)
#define DONNER_APPLE_STYLESHEET_IMPORT_MINSIZE 1
#endif
#endif

#if defined(DONNER_APPLE_STYLESHEET_IMPORT_MINSIZE)
#pragma clang attribute push(__attribute__((minsize)), apply_to = function)
#endif

namespace donner::svg::components {

namespace {

constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";

/// The URL of a sheet if relative references in the sheet can be resolved against it.
std::optional<std::string_view> BaseForReferences(std::string_view sheetUrl UTILS_LIFETIME_BOUND) {
  return IsHierarchicalUrl(sheetUrl) ? std::optional(sheetUrl) : std::nullopt;
}

/**
 * Resolve the relative `url()` sources of an imported sheet's font faces against the sheet's own
 * URL, as CSS specifies. Sources that cannot be resolved are dropped rather than being resolved
 * against the document by mistake.
 *
 * @param sheet Sheet to edit.
 * @param sheetUrl URL of the sheet, or `std::nullopt` if it is not hierarchical.
 */
void RebaseFontFaceSources(css::Stylesheet& sheet, std::optional<std::string_view> sheetUrl) {
  sheet.editFontFaces([&](css::FontFace& fontFace) {
    std::erase_if(fontFace.sources, [&](css::FontFaceSource& source) {
      if (source.kind != css::FontFaceSource::Kind::Url) {
        return false;
      }
      std::optional<std::string> resolved =
          ResolveUrlReference(sheetUrl, std::get<RcString>(source.payload));
      if (!resolved.has_value() || resolved->empty()) {
        return true;
      }
      source.payload = RcString(*resolved);
      return false;
    });
  });
}

/**
 * Convert \p url, which an imported sheet contains, for use in the document, see
 * \ref LoadStylesheetImports.
 *
 * @param url URL to convert.
 * @param sheetUrl URL of the sheet, or `std::nullopt` if relative references cannot be resolved
 *   against it. A \p url that names the document only relative to the document is then empty and
 *   names nothing.
 * @param inSheet Matches URLs relative to the sheet.
 * @param inDocument Matches URLs relative to the document.
 * @param budget Charged with the size of the URLs that are resolved. Without enough bytes, the
 *   result is empty as well.
 */
RcString RebaseUrl(const RcString& url, std::optional<std::string_view> sheetUrl,
                   const DocumentUrlMatcher& inSheet, const DocumentUrlMatcher& inDocument,
                   StylesheetImportBudget& budget) {
  const Reference reference(url);
  if (!reference.isExternal()) {
    return url;
  }
  if (inSheet.matches(url)) {
    return RcString("#" + reference.fragment());
  }
  if (!inDocument.matches(url)) {
    return url;
  }
  if (!sheetUrl.has_value()) {
    return RcString();
  }
  // INVARIANT: Resolving reads the whole sheet URL even if the result is short, so the charge comes
  // first and covers both URLs.
  if (!budget.chargeBytes(sheetUrl->size() + url.size())) {
    return RcString();
  }
  return RcString(ResolveUrlReference(sheetUrl, url).value_or(""));
}

/// Apply \p rebase to each URL in \p values, quoted or not. The CSS parser limits the nesting.
void RebaseUrlValues(std::vector<css::ComponentValue>& values,
                     const std::function<RcString(const RcString&)>& rebase) {
  for (css::ComponentValue& value : values) {
    if (const auto* url = value.tryGetToken<css::Token::Url>()) {
      const css::Token& token = value.get<css::Token>();
      value = css::ComponentValue(
          css::Token(css::Token::Url(rebase(url->value), url->payloadOffset, url->payloadLength),
                     token.offset().offset.value(), token.sourceByteLength()));
    } else if (value.is<css::SimpleBlock>()) {
      RebaseUrlValues(value.get<css::SimpleBlock>().values, rebase);
    } else if (value.is<css::Function>()) {
      auto& function = value.get<css::Function>();
      if (!function.name.equalsLowercase("url")) {
        RebaseUrlValues(function.values, rebase);
        continue;
      }
      for (css::ComponentValue& argument : function.values) {
        if (const auto* string = argument.tryGetToken<css::Token::String>()) {
          const css::Token& token = argument.get<css::Token>();
          argument = css::ComponentValue(css::Token(css::Token::String(rebase(string->value)),
                                                    token.offset().offset.value(),
                                                    token.sourceByteLength()));
        }
      }
    }
  }
}

/// Apply \p rebase to `url()` and `image-set()` URLs inside a `cursor` declaration, leaving
/// `type("...")` strings untouched.
void RebaseCursorUrlValues(std::vector<css::ComponentValue>& values, bool insideImageSet,
                           const std::function<RcString(const RcString&)>& rebase);

void RebaseCursorUrlFunction(css::Function& function,
                             const std::function<RcString(const RcString&)>& rebase) {
  if (function.name.equalsLowercase("type")) {
    return;
  }
  if (function.name.equalsLowercase("url")) {
    for (css::ComponentValue& argument : function.values) {
      if (const auto* string = argument.tryGetToken<css::Token::String>()) {
        const css::Token& token = argument.get<css::Token>();
        argument = css::ComponentValue(css::Token(css::Token::String(rebase(string->value)),
                                                  token.offset().offset.value(),
                                                  token.sourceByteLength()));
      }
    }
    return;
  }
  const bool insideImageSet = function.name.equalsLowercase("image-set") ||
                              function.name.equalsLowercase("-webkit-image-set");
  RebaseCursorUrlValues(function.values, insideImageSet, rebase);
}

void RebaseCursorUrlValues(std::vector<css::ComponentValue>& values, bool insideImageSet,
                           const std::function<RcString(const RcString&)>& rebase) {
  for (css::ComponentValue& value : values) {
    if (const auto* url = value.tryGetToken<css::Token::Url>()) {
      const css::Token& token = value.get<css::Token>();
      value = css::ComponentValue(
          css::Token(css::Token::Url(rebase(url->value), url->payloadOffset, url->payloadLength),
                     token.offset().offset.value(), token.sourceByteLength()));
    } else if (insideImageSet && value.isToken<css::Token::String>()) {
      const auto* string = value.tryGetToken<css::Token::String>();
      const css::Token& token = value.get<css::Token>();
      value =
          css::ComponentValue(css::Token(css::Token::String(rebase(string->value)),
                                         token.offset().offset.value(), token.sourceByteLength()));
    } else if (value.is<css::SimpleBlock>()) {
      RebaseCursorUrlValues(value.get<css::SimpleBlock>().values, insideImageSet, rebase);
    } else if (value.is<css::Function>()) {
      RebaseCursorUrlFunction(value.get<css::Function>(), rebase);
    }
  }
}

/// Whether the URLs in the declaration \p name can name a resource that is loaded, so that each of
/// them must have the base URL of its sheet. Also true for custom properties, which can be used in
/// such a declaration.
bool LoadsResources(std::string_view name) {
  return name.starts_with("--") || StringUtils::EqualsLowercase(name, std::string_view("cursor")) ||
         StringUtils::EqualsLowercase(name, std::string_view("fill")) ||
         StringUtils::EqualsLowercase(name, std::string_view("stroke"));
}

/// Rebase one URL of a declaration that \ref LoadsResources against \p sheetUrl, charging
/// \p budget for relative resolution. If \p mayNameElement is true, a URL of the document
/// itself becomes a fragment, and a fragment stays as it is.
RcString RebaseResourceUrl(const RcString& url, bool mayNameElement,
                           std::optional<std::string_view> sheetUrl,
                           const std::optional<DocumentUrlMatcher>& inSheet,
                           StylesheetImportBudget& budget) {
  std::string storage;
  const std::string_view stripped = StripUrlWhitespace(std::string_view(url), storage);
  if (stripped.empty()) {
    return RcString();
  }
  if (mayNameElement) {
    const Reference reference{RcString(stripped)};
    if (!reference.isExternal()) {
      return url;
    }
    if (inSheet && inSheet->matches(stripped)) {
      if (const RcString fragment = reference.fragment(); !fragment.empty()) {
        return RcString("#" + std::string(fragment));
      }
    }
  }
  // INVARIANT: Absolute and opaque URLs do not read `sheetUrl`, so return them without charging it.
  if (std::optional<std::string> selfResolved = ResolveUrlReference(std::nullopt, stripped)) {
    return RcString(*selfResolved);
  }
  if (!sheetUrl.has_value()) {
    return RcString();
  }
  if (!budget.chargeBytes(sheetUrl->size() + stripped.size())) {
    return RcString();
  }
  return RcString(ResolveUrlReference(sheetUrl, stripped).value_or(""));
}

/// Resolve the URLs of each declaration that \ref LoadsResources in an imported sheet against the
/// sheet's own URL, so `var()` substitution preserves the declaring stylesheet base. Unresolvable
/// relative URLs become empty so they never resolve against the document by mistake.
void RebaseResourceDeclarations(css::Stylesheet& sheet, std::optional<std::string_view> sheetUrl,
                                std::string_view documentUrl, StylesheetImportBudget& budget) {
  if (sheetUrl.has_value() && sheetUrl->size() > kMaximumDocumentUrlBytes) {
    sheetUrl.reset();
  }
  const std::optional<DocumentUrlMatcher> inSheet =
      !documentUrl.empty() ? std::optional<DocumentUrlMatcher>(std::in_place, documentUrl, sheetUrl)
                           : std::nullopt;
  sheet.editDeclarations([&](css::Declaration& declaration) {
    const std::string_view name(declaration.name);
    if (!LoadsResources(name)) {
      return;
    }
    const bool isCursor = StringUtils::EqualsLowercase(name, std::string_view("cursor"));
    RebaseCursorUrlValues(declaration.values, /*insideImageSet=*/false, [&](const RcString& url) {
      return RebaseResourceUrl(url, /*mayNameElement=*/!isCursor, sheetUrl, inSheet, budget);
    });
  });
}

/// Depth-first loader for one root stylesheet; see \ref LoadStylesheetImports.
class ImportLoader {
public:
  ImportLoader(const css::MediaEnvironment& media, const StylesheetImportFetch& fetch,
               StylesheetImportBudget& budget, ParseWarningSink& warnings,
               std::vector<StylesheetImportOrigin>* origins, std::string_view documentUrl)
      : media_(media),
        fetch_(fetch),
        budget_(budget),
        warnings_(warnings),
        origins_(origins),
        documentUrl_(documentUrl) {}

  void loadRoot(const css::Stylesheet& stylesheet) {
    for (std::size_t i = 0; i < stylesheet.imports().size(); ++i) {
      const auto& import = stylesheet.imports()[i];
      loadImport(import.url, "", import.sourceOffset, 1, i);
    }
  }

  std::vector<css::Stylesheet> takeResult() { return std::move(result_); }

private:
  void warn(const char* reason, FileOffset offset) {
    warnings_.add([&] { return ParseDiagnostic::Warning(reason, offset); });
  }

  /// Warn if a '#' may have cut off a `data:` stylesheet. CSS drops a rule that is cut off without
  /// an error, so a missing "%23" is easy to overlook.
  void warnAboutUnescapedHash(const std::string& resolvedUrl, FileOffset offset) {
    if (Reference(RcString(resolvedUrl)).mayHaveUnescapedHash()) {
      warn(
          "CSS @import of a data: URL ends at the first '#'. A '#' that is part of the stylesheet "
          "must be written as '%23'",
          offset);
    }
  }

  /// The limit that an import at \p depth exceeds before its fetch, if any.
  const char* exceededLimit(std::size_t depth) const {
    if (depth > StylesheetImportBudget::kMaximumDepth) {
      return "CSS @import nesting exceeds the depth limit; the nested import is ignored";
    }
    if (budget_.remainingImports == 0) {
      return "CSS @import count exceeds the document limit; the import is ignored";
    }
    if (budget_.remainingBytes == 0) {
      return "CSS @import bytes exceed the document limit; the import is ignored";
    }
    return nullptr;
  }

  /// Check everything that applies before a fetch; return the refusal reason, if any.
  const char* admissionFailure(const std::string& resolvedUrl, std::size_t depth) {
    // INVARIANT: Look for a cycle before the limits. It is an error in the sheets, so it must not
    // count as content that a limit left out.
    if (std::find(path_.begin(), path_.end(), resolvedUrl) != path_.end()) {
      return "CSS @import cycle detected; the repeated stylesheet is ignored";
    }
    const char* limit = exceededLimit(depth);
    budget_.exceeded |= limit != nullptr;
    return limit;
  }

  /// Validate fetched bytes and charge them to the byte budget; return the CSS text on success.
  std::optional<std::string_view> admitText(const UrlLoader::Result& loaded, FileOffset offset) {
    if (!loaded.mimeType.empty() && !StringUtils::EqualsLowercase(std::string_view(loaded.mimeType),
                                                                  std::string_view("text/css"))) {
      warn("CSS @import target is not a text/css resource; the import is ignored", offset);
      return std::nullopt;
    }
    if (!budget_.chargeBytes(loaded.data.size())) {
      warn("CSS @import bytes exceed the document limit; the import is ignored", offset);
      return std::nullopt;
    }
    std::string_view text(reinterpret_cast<const char*>(loaded.data.data()),  // NOLINT
                          loaded.data.size());
    if (!Utf8::IsValidString(text)) {
      warn("CSS @import target is not valid UTF-8; the import is ignored", offset);
      return std::nullopt;
    }
    if (text.starts_with(kUtf8Bom)) {
      text.remove_prefix(kUtf8Bom.size());
    }
    return text;
  }

  /// Charge the parsed size of an imported sheet; return false if it exceeds the budget. A sheet
  /// that lost rules to a limit of the parser is admitted without them.
  bool admitParsed(const css::Stylesheet& sheet, FileOffset offset) {
    const css::Stylesheet::SecurityStats& stats = sheet.securityStats();
    budget_.exceeded |= stats.rejected;
    if (stats.rules > budget_.remainingRules ||
        stats.componentValues > budget_.remainingComponentValues) {
      budget_.remainingRules = 0;
      budget_.remainingComponentValues = 0;
      budget_.exceeded = true;
      warn("CSS @import parsed size exceeds the document limit; the import is ignored", offset);
      return false;
    }
    budget_.remainingRules -= stats.rules;
    budget_.remainingComponentValues -= stats.componentValues;
    return true;
  }

  /// Convert the URLs in the declarations of \p sheet, see \ref RebaseUrl.
  void rebaseDeclarations(css::Stylesheet& sheet, std::optional<std::string_view> sheetUrl) {
    if (documentUrl_.empty()) {
      return;
    }
    // INVARIANT: The document chooses the sheet URL, and each value that is resolved against it can
    // add that much text, so a longer URL is no base for the declarations.
    if (sheetUrl.has_value() && sheetUrl->size() > kMaximumDocumentUrlBytes) {
      sheetUrl.reset();
    }
    const DocumentUrlMatcher inSheet(documentUrl_, sheetUrl);
    const DocumentUrlMatcher inDocument(documentUrl_);
    sheet.editDeclarations([&](css::Declaration& declaration) {
      if (LoadsResources(declaration.name)) {
        return;
      }
      RebaseUrlValues(declaration.values, [&](const RcString& url) {
        return RebaseUrl(url, sheetUrl, inSheet, inDocument, budget_);
      });
    });
  }

  /// Load the import of \p url in the sheet at \p baseUrl, which is empty for the root and
  /// `std::nullopt` for a sheet whose URL is not hierarchical.
  void loadImport(std::string_view url, std::optional<std::string_view> baseUrl, FileOffset offset,
                  std::size_t depth, std::size_t importIndex) {
    std::optional<std::string> resolved = ResolveUrlReference(baseUrl, url);
    if (!resolved.has_value()) {
      warn("CSS @import relative URL cannot be resolved against a non-hierarchical stylesheet URL",
           offset);
      return;
    }
    if (resolved->empty()) {
      // INVARIANT: A reference such as "." names the document or a folder, never a stylesheet.
      warn("CSS @import target resolves to the document itself; the import is ignored", offset);
      return;
    }
    if (const char* failure = admissionFailure(*resolved, depth)) {
      warn(failure, offset);
      return;
    }
    --budget_.remainingImports;
    warnAboutUnescapedHash(*resolved, offset);

    auto fetched = fetch_(*resolved, budget_.remainingBytes);
    if (const auto* reason = std::get_if<RcString>(&fetched)) {
      warnings_.add([&] { return ParseDiagnostic::Warning(*reason, offset); });
      return;
    }
    const std::optional<std::string_view> text =
        admitText(std::get<UrlLoader::Result>(fetched), offset);
    if (!text.has_value()) {
      return;
    }

    ParseWarningSink importedSheetWarnings = ParseWarningSink::Disabled();
    css::Stylesheet sheet = css::parser::StylesheetParser::Parse(
        *text, importedSheetWarnings,
        {.media = media_,
         .supportsDeclaration = &PropertyRegistry::supportsDeclaration,
         .supportsFontSource = &IsFontSourceSupported});
    if (!admitParsed(sheet, offset)) {
      return;
    }

    const std::optional<std::string_view> sheetUrl = BaseForReferences(*resolved);
    RebaseFontFaceSources(sheet, sheetUrl);
    RebaseResourceDeclarations(sheet, sheetUrl, documentUrl_, budget_);
    rebaseDeclarations(sheet, sheetUrl);
    path_.push_back(*resolved);
    const std::size_t firstChildEntry = result_.size();
    for (std::size_t i = 0; i < sheet.imports().size(); ++i) {
      loadImport(sheet.imports()[i].url, sheetUrl, offset, depth + 1, i);
    }
    path_.pop_back();
    if (origins_) {
      const std::size_t entry = result_.size();
      for (auto& child : std::span(*origins_).subspan(firstChildEntry)) {
        if (!child.parentEntry) {
          child.parentEntry = entry;
        }
      }
      origins_->push_back({importIndex, std::nullopt});
    }
    result_.push_back(std::move(sheet));
  }

  const css::MediaEnvironment& media_;
  const StylesheetImportFetch& fetch_;
  StylesheetImportBudget& budget_;
  ParseWarningSink& warnings_;
  std::vector<StylesheetImportOrigin>* origins_;
  std::string_view documentUrl_;
  /// Resolved URLs of the stylesheets currently being loaded, outermost first.
  std::vector<std::string> path_;
  std::vector<css::Stylesheet> result_;
};

}  // namespace

std::vector<css::Stylesheet> LoadStylesheetImports(
    const css::Stylesheet& stylesheet, const css::MediaEnvironment& media,
    const StylesheetImportFetch& fetch, StylesheetImportBudget& budget, ParseWarningSink& warnings,
    std::vector<StylesheetImportOrigin>* origins, std::string_view documentUrl) {
  if (origins) {
    origins->clear();
  }
  ImportLoader loader(media, fetch, budget, warnings, origins, documentUrl);
  loader.loadRoot(stylesheet);
  return loader.takeResult();
}

}  // namespace donner::svg::components

#if defined(DONNER_APPLE_STYLESHEET_IMPORT_MINSIZE)
#pragma clang attribute pop
#undef DONNER_APPLE_STYLESHEET_IMPORT_MINSIZE
#endif
