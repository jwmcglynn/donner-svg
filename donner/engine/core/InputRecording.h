#pragma once
/// @file
/// Recording and replay of per-step input.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseResult.h"
#include "donner/base/Utils.h"
#include "donner/engine/core/InputMap.h"

namespace donner::engine {

/**
 * The \ref ActionFrame of every step of a play session, with the action names they refer to.
 *
 * Together with the seed this reproduces a session exactly. The byte format is little-endian and
 * versioned; \ref Deserialize treats its input as untrusted.
 *
 * ```
 * InputRecording recording(input.actionNames());
 * // Per step:
 * ActionFrame frame = input.sample();
 * recording.append(frame);
 * // Later:
 * const std::string bytes = recording.serialize();
 * ParseResult<InputRecording> replay = InputRecording::Deserialize(bytes);
 * ```
 */
class InputRecording {
public:
  /// Most steps in one recording (about 38 hours at 60 Hz).
  static constexpr size_t kMaxFrames = 8'388'608;
  /// Most bytes accepted by \ref Deserialize.
  static constexpr size_t kMaxBytes = 256u * 1024u * 1024u;

  /// Creates an empty recording with no actions.
  InputRecording() = default;

  /**
   * Creates an empty recording for these actions.
   *
   * @param actionNames Names indexed by \ref ActionId, as from \ref InputMap::actionNames.
   */
  explicit InputRecording(std::vector<std::string> actionNames);

  /**
   * Appends the frame of the next step. Missing values are stored as zero and extra values are
   * dropped, so every stored frame has one value per action.
   *
   * @return False once \ref kMaxFrames is reached.
   */
  bool append(const ActionFrame& frame);

  /// Number of recorded steps.
  size_t size() const { return frames_.size(); }

  /// The frame of step \p index; an all-zero frame past the end.
  ActionFrame frame(size_t index) const;

  /// Action names indexed by \ref ActionId.
  const std::vector<std::string>& actionNames() const UTILS_LIFETIME_BOUND { return names_; }

  /// Encodes the recording.
  std::string serialize() const;

  /**
   * Decodes a recording, refusing anything malformed, truncated, too large or with trailing
   * bytes.
   *
   * @param bytes Output of \ref serialize.
   */
  static ParseResult<InputRecording> Deserialize(std::string_view bytes);

  /// Equality.
  bool operator==(const InputRecording&) const = default;

private:
  std::vector<std::string> names_;
  std::vector<ActionFrame> frames_;
};

}  // namespace donner::engine
