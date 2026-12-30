#include "donner/editor/CommandQueue.h"

#include <algorithm>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "donner/base/EcsRegistry.h"

namespace donner::editor {

namespace {

bool IsStructuralReplace(EditorCommand::Kind kind) {
  return kind == EditorCommand::Kind::ReplaceDocument;
}

/// Coalescing key for attribute commands: the element plus the attribute's qualified name.
using AttributeSlotKey = std::tuple<Entity, std::string, std::string>;

AttributeSlotKey AttributeSlotKeyFor(const EditorCommand& command) {
  return AttributeSlotKey(command.element->entity(), command.attributeNamespacePrefix,
                          command.attributeName);
}

void StopAttributeCoalescingAtRemoval(const EditorCommand& command,
                                      std::map<AttributeSlotKey, std::size_t>& attributeSlots) {
  if (command.kind == EditorCommand::Kind::RemoveAttribute && command.element.has_value()) {
    attributeSlots.erase(AttributeSlotKeyFor(command));
  }
}

}  // namespace

std::optional<std::string> CommandQueue::pendingStyleAttribute(
    const svg::SVGElement& element) const {
  for (auto it = pending_.rbegin(); it != pending_.rend(); ++it) {
    if (IsStructuralReplace(it->kind)) {
      break;
    }
    if (!it->element.has_value() || *it->element != element || it->attributeName != "style" ||
        !it->attributeNamespacePrefix.empty()) {
      continue;
    }
    if (it->kind == EditorCommand::Kind::SetAttribute) {
      return it->attributeValue;
    }
    if (it->kind == EditorCommand::Kind::RemoveAttribute) {
      return std::string();
    }
  }
  return std::nullopt;
}

std::uint64_t CommandQueue::split() {
  const std::uint64_t position = endPosition();
  if (splits_.empty() || splits_.back() != position) {
    splits_.push_back(position);
  }
  return position;
}

void CommandQueue::dropFrom(std::uint64_t position) {
  const std::size_t kept = position > firstPosition_
                               ? static_cast<std::size_t>(std::min<std::uint64_t>(
                                     position - firstPosition_, pending_.size()))
                               : 0;
  pending_.erase(pending_.begin() + static_cast<std::ptrdiff_t>(kept), pending_.end());
  if (pending_.empty()) {
    splits_.clear();
  } else {
    std::erase_if(splits_, [this](std::uint64_t split) { return split > endPosition(); });
  }
}

CommandQueue::FlushResult CommandQueue::flush() {
  if (pending_.empty()) {
    return {};
  }

  // INVARIANT: Drop everything queued before the latest ReplaceDocument. The new document
  // invalidates the element handles that earlier commands hold.
  std::size_t startIndex = 0;
  bool hadReplaceDocument = false;
  for (std::size_t i = 0; i < pending_.size(); ++i) {
    if (IsStructuralReplace(pending_[i].kind)) {
      hadReplaceDocument = true;
      startIndex = i;
    }
  }

  FlushResult result;
  result.hadReplaceDocument = hadReplaceDocument;
  result.effectiveCommands.reserve(pending_.size() - startIndex);

  // INVARIANT: A later SetTransform of an element overwrites the earlier one in its slot, so the
  // order across elements stays. The entity is only a key here and is not looked up.
  std::unordered_map<Entity, std::size_t> setTransformSlot;

  // INVARIANT: SetAttribute collapses in the same way, by element and qualified attribute name.
  // `href` and `xlink:href` are distinct.
  std::map<AttributeSlotKey, std::size_t> setAttributeSlot;

  auto split = splits_.begin();
  const auto passSplitsBefore = [&](std::size_t index) {
    for (; split != splits_.end() && *split <= firstPosition_ + index; ++split) {
      result.splits.push_back(
          Split{.position = *split, .commandIndex = result.effectiveCommands.size()});
      setTransformSlot.clear();
      setAttributeSlot.clear();
    }
  };

  for (std::size_t i = startIndex; i < pending_.size(); ++i) {
    passSplitsBefore(i);
    EditorCommand& cmd = pending_[i];
    StopAttributeCoalescingAtRemoval(cmd, setAttributeSlot);

    if (cmd.kind == EditorCommand::Kind::SetTransform && cmd.element.has_value()) {
      const Entity key = cmd.element->entity();
      auto [it, inserted] = setTransformSlot.try_emplace(key, result.effectiveCommands.size());
      if (inserted) {
        result.effectiveCommands.push_back(std::move(cmd));
      } else {
        result.effectiveCommands[it->second] = std::move(cmd);
      }
    } else if (cmd.kind == EditorCommand::Kind::SetAttribute && cmd.element.has_value()) {
      auto [it, inserted] =
          setAttributeSlot.try_emplace(AttributeSlotKeyFor(cmd), result.effectiveCommands.size());
      if (inserted) {
        result.effectiveCommands.push_back(std::move(cmd));
      } else {
        result.effectiveCommands[it->second] = std::move(cmd);
      }
    } else {
      result.effectiveCommands.push_back(std::move(cmd));
    }
  }

  passSplitsBefore(pending_.size());
  firstPosition_ = endPosition();
  pending_.clear();
  splits_.clear();
  return result;
}

}  // namespace donner::editor
