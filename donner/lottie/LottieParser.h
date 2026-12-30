#pragma once
/// @file

#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include "donner/lottie/LottieError.h"
#include "donner/lottie/LottieLimits.h"
#include "donner/lottie/LottieTypes.h"

namespace donner::lottie {

/**
 * Parse a Lottie JSON byte buffer into an immutable internal \ref AnimationData object.
 *
 * @param bytes UTF-8 JSON bytes.
 * @param limits Resource limits applied to JSON parsing and Lottie schema expansion.
 * @return Parsed \ref AnimationData or \ref LottieError.
 */
[[nodiscard]] std::variant<AnimationData, LottieError> ParseLottieJson(
    std::span<const std::uint8_t> bytes, const LottieLimits& limits);

}  // namespace donner::lottie
