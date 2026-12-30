#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/base/Utils.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/editor/ai_import/AiImportLimits.h"
#include "donner/editor/ai_import/AiToSvgConverter.h"
#include "donner/editor/ai_import/PdfStreamFilters.h"

namespace donner::editor::ai_import {

/// LibFuzzer entry point exercising stream filters, predictors, filter chains, and full
/// `.ai`-to-SVG conversion with tight per-input resource limits.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, std::size_t size) {
  if (size == 0u) {
    return 0;
  }
  const std::span<const uint8_t> bytes(data, size);

  AiImportLimits limits;
  limits.maxInputBytes = 256u * 1024u;
  limits.maxObjects = 512u;
  limits.maxXrefEntries = 512u;
  limits.maxXrefChainDepth = 8u;
  limits.maxObjectStreamObjects = 512u;
  limits.maxDictEntries = 128u;
  limits.maxArrayElements = 512u;
  limits.maxStringBytes = 16u * 1024u;
  limits.maxNameBytes = 256u;
  limits.maxNestingDepth = 16u;
  limits.maxStreamCompressedBytes = 128u * 1024u;
  limits.maxStreamDecodedBytes = 128u * 1024u;
  limits.maxTotalDecodedBytes = 256u * 1024u;
  limits.maxExpansionRatio = 16u;
  limits.maxFilterChainLength = 4u;
  limits.maxOperators = 4'096u;
  limits.maxPathSegments = 4'096u;
  limits.maxElements = 4'096u;
  limits.maxSvgOutputBytes = 256u * 1024u;
  limits.maxIndirectRefDepth = 8u;
  limits.maxFunctionNodes = 64u;
  limits.maxFunctionStackDepth = 32u;
  limits.maxFunctionOps = 128u;
  limits.maxDeviceNColorants = 16u;
  limits.maxPagesVisited = 256u;

  const std::uint8_t selector = bytes[0] & 0x07u;
  const std::span<const uint8_t> payload = bytes.subspan(1u);
  switch (selector) {
    case 0: (void)DecodeAsciiHex(payload, 32u * 1024u); break;
    case 1: (void)DecodeAscii85(payload, 32u * 1024u); break;
    case 2: (void)DecodeLzw(payload, 32u * 1024u, (bytes[0] & 0x08u) ? 1 : 0, 16u); break;
    case 3: (void)DecodeFlate(payload, 32u * 1024u, 16u); break;
    case 4: {
      if (payload.size() >= 3u) {
        const PredictorParams params{
            .predictor = (payload[0] & 1u) ? 2 : (10 + (payload[0] % 6)),
            .colors = 1 + (payload[1] % 4),
            .bitsPerComponent = (payload[2] & 1u) ? 16 : 8,
            .columns = 1 + (payload[2] % 32),
        };
        (void)ApplyPdfPredictor(payload.subspan(3u), params, 32u * 1024u);
      }
      break;
    }
    case 6: {
      std::size_t budget = 0u;
      const StreamFilterSpec chain[2] = {
          StreamFilterSpec{.name = "ASCII85Decode"},
          StreamFilterSpec{.name = "FlateDecode"},
      };
      (void)DecodeStreamFilterChain(payload, chain, limits, &budget);
      break;
    }
    default: {
      auto res = ConvertAiToSvg(bytes, limits);
      if (res.has_value()) {
        auto parsed = xml::XMLParser::Parse(res->svg);
        UTILS_RELEASE_ASSERT_MSG(!parsed.hasError(), "Converted SVG failed XMLParser::Parse");
      }
      break;
    }
  }
  return 0;
}

}  // namespace donner::editor::ai_import
