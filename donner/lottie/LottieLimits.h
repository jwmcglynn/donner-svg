#pragma once
/// @file

#include <cstddef>

namespace donner::lottie {

/// Resource limits enforced while parsing and rendering untrusted Lottie inputs.
struct LottieLimits {
  std::size_t maxInputBytes = 16u * 1024u * 1024u;         //!< Max encoded JSON or `.lottie` bytes.
  std::size_t maxUncompressedBytes = 32u * 1024u * 1024u;  //!< Max total `.lottie` extracted bytes.
  std::size_t maxArchiveEntries = 64u;                     //!< Max `.lottie` ZIP entries.
  std::size_t maxCompressionRatio = 100u;                  //!< Max `.lottie` inflate ratio.
  std::size_t maxJsonDepth = 64u;                          //!< Max JSON container nesting depth.
  std::size_t maxJsonNodes = 200000u;                      //!< Max total JSON nodes.
  std::size_t maxJsonStringBytes = 4u * 1024u * 1024u;     //!< Max bytes per JSON string.
  std::size_t maxTotalStringBytes = 16u * 1024u * 1024u;   //!< Max total JSON string bytes.
  std::size_t maxObjectMembers = 8192u;                    //!< Max members per JSON object.
  std::size_t maxArrayElements = 65536u;                   //!< Max elements per JSON array.
  double maxDimension = 16384.0;                           //!< Max composition width or height.
  double maxFrameRate = 240.0;                             //!< Max frames per second.
  double maxDurationSeconds = 600.0;                       //!< Max composition duration in seconds.
  std::size_t maxLayers = 1024u;                           //!< Max layers per composition.
  std::size_t maxAssets = 256u;                            //!< Max assets per composition.
  std::size_t maxShapesPerLayer = 1024u;                   //!< Max shape items per layer.
  std::size_t maxTotalShapes = 16384u;                     //!< Max total shape items across layers.
  std::size_t maxVerticesPerShape = 8192u;                 //!< Max vertices in one Bézier shape.
  std::size_t maxTotalVertices = 131072u;                  //!< Max total vertices in a composition.
  std::size_t maxKeyframesPerProperty = 4096u;             //!< Max keyframes on one property.
  std::size_t maxGroupNestingDepth = 32u;                  //!< Max nested shape groups.
  std::size_t maxPrecompDepth = 16u;                       //!< Max nested precomp depth.
  std::size_t maxDrawCallsPerFrame = 8192u;                //!< Max draw calls emitted per frame.
  std::size_t maxRepeaterCopies = 128u;                    //!< Max copies per repeater modifier.
  std::size_t maxGradientStops = 256u;                     //!< Max color stops per gradient.
  std::size_t maxMasksPerLayer = 32u;                      //!< Max vector masks on one layer.
  std::size_t maxImagePixels = 4096u * 4096u;              //!< Max pixels per embedded image.
  std::size_t maxTotalImageBytes = 64u * 1024u * 1024u;    //!< Max decoded image RGBA bytes.
};

}  // namespace donner::lottie
