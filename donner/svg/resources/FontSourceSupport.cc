#include "donner/svg/resources/FontSourceSupport.h"

#include "donner/svg/resources/FontCatalogTypes.h"
#include "donner/svg/text/TextTier.h"

namespace donner::svg {

bool IsFontSourceSupported(const css::FontFaceSource& source) {
  return AreFontSourceHintsSupported(source.formatHint, source.formatHintFromMime, source.techHints,
                                     {.woff2 = IsWoff2BuiltIn(), .fullText = IsFullTextBuiltIn()});
}

}  // namespace donner::svg
