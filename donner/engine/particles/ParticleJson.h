#pragma once
/// @file

#include <string_view>

#include "donner/base/Expected.h"
#include "donner/engine/particles/ParticleTypes.h"

namespace donner::engine {

/**
 * Parse a particle effect description from untrusted UTF-8 JSON.
 *
 * Accepts either a multi-emitter object (`{"emitters": [...], "subEmitters": [...]}`) or a single
 * emitter object at the root. Enforces all \ref ParticleLimits before allocating and validates the
 * resulting description.
 *
 * @param json UTF-8 JSON text.
 * @return Validated \ref ParticleEffectDescription, or a \ref ParticleError on failure.
 */
[[nodiscard]] Expected<ParticleEffectDescription, ParticleError> ParseParticleEffectJson(
    std::string_view json);

/**
 * Parse a single emitter description from untrusted UTF-8 JSON.
 *
 * @param json UTF-8 JSON object text describing one emitter.
 * @return Validated \ref EmitterDescription, or a \ref ParticleError on failure.
 */
[[nodiscard]] Expected<EmitterDescription, ParticleError> ParseEmitterJson(std::string_view json);

}  // namespace donner::engine
