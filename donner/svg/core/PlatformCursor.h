#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <utility>

#include "donner/base/Utils.h"
#include "donner/svg/core/CursorType.h"

namespace donner::svg {

/**
 * Platform-independent standard cursor shapes that hosts map onto native window-system cursors.
 *
 * Hosts that render custom cursor images use \ref CursorLoader first and fall back to this enum
 * when no image candidate succeeds.
 */
enum class PlatformCursor : uint8_t {
  Arrow,          //!< Standard default arrow pointer.
  Hidden,         //!< No cursor is displayed.
  PointingHand,   //!< Hand cursor indicating a clickable target.
  Crosshair,      //!< Precision crosshair cursor.
  IBeam,          //!< Horizontal text-selection beam.
  VerticalIBeam,  //!< Vertical text-selection beam.
  OpenHand,       //!< Open hand indicating draggable content.
  ClosedHand,     //!< Closed hand indicating an active drag.
  NotAllowed,     //!< Prohibited action or invalid drop target.
  ResizeAll,      //!< Omnidirectional move or pan cursor.
  ResizeEW,       //!< Horizontal resize cursor.
  ResizeNS,       //!< Vertical resize cursor.
  ResizeNESW,     //!< Diagonal north-east/south-west resize cursor.
  ResizeNWSE,     //!< Diagonal north-west/south-east resize cursor.
  Help,           //!< Contextual help indicator.
  Wait,           //!< Blocking busy indicator.
  Progress,       //!< Background busy indicator while interaction remains possible.
  ContextMenu,    //!< Context menu indicator.
  Alias,          //!< Alias or shortcut creation indicator.
  Copy,           //!< Copy-drop indicator.
  ZoomIn,         //!< Zoom-in magnifier cursor.
  ZoomOut,        //!< Zoom-out magnifier cursor.
};

/// Output stream operator for \ref PlatformCursor.
inline std::ostream& operator<<(std::ostream& os, PlatformCursor cursor) {
  switch (cursor) {
    case PlatformCursor::Arrow: return os << "arrow";
    case PlatformCursor::Hidden: return os << "hidden";
    case PlatformCursor::PointingHand: return os << "pointing-hand";
    case PlatformCursor::Crosshair: return os << "crosshair";
    case PlatformCursor::IBeam: return os << "i-beam";
    case PlatformCursor::VerticalIBeam: return os << "vertical-i-beam";
    case PlatformCursor::OpenHand: return os << "open-hand";
    case PlatformCursor::ClosedHand: return os << "closed-hand";
    case PlatformCursor::NotAllowed: return os << "not-allowed";
    case PlatformCursor::ResizeAll: return os << "resize-all";
    case PlatformCursor::ResizeEW: return os << "resize-ew";
    case PlatformCursor::ResizeNS: return os << "resize-ns";
    case PlatformCursor::ResizeNESW: return os << "resize-nesw";
    case PlatformCursor::ResizeNWSE: return os << "resize-nwse";
    case PlatformCursor::Help: return os << "help";
    case PlatformCursor::Wait: return os << "wait";
    case PlatformCursor::Progress: return os << "progress";
    case PlatformCursor::ContextMenu: return os << "context-menu";
    case PlatformCursor::Alias: return os << "alias";
    case PlatformCursor::Copy: return os << "copy";
    case PlatformCursor::ZoomIn: return os << "zoom-in";
    case PlatformCursor::ZoomOut: return os << "zoom-out";
  }

  UTILS_UNREACHABLE();  // LCOV_EXCL_LINE
}

/**
 * Maps a CSS \ref CursorType keyword to a \ref PlatformCursor role.
 *
 * @param type Cascaded CSS cursor keyword.
 * @param overSelectableText When true, `CursorType::Auto` maps to \ref PlatformCursor::IBeam.
 * @return Corresponding platform cursor role.
 */
constexpr PlatformCursor MapCursorTypeToPlatform(CursorType type, bool overSelectableText = false) {
  if (type == CursorType::Auto) {
    return overSelectableText ? PlatformCursor::IBeam : PlatformCursor::Arrow;
  }

  constexpr std::array<std::pair<CursorType, PlatformCursor>, 36> kMappings{{
      {CursorType::Auto, PlatformCursor::Arrow},
      {CursorType::Default, PlatformCursor::Arrow},
      {CursorType::None, PlatformCursor::Hidden},
      {CursorType::Pointer, PlatformCursor::PointingHand},
      {CursorType::Crosshair, PlatformCursor::Crosshair},
      {CursorType::Move, PlatformCursor::ResizeAll},
      {CursorType::Text, PlatformCursor::IBeam},
      {CursorType::Wait, PlatformCursor::Wait},
      {CursorType::Help, PlatformCursor::Help},
      {CursorType::NotAllowed, PlatformCursor::NotAllowed},
      {CursorType::Grab, PlatformCursor::OpenHand},
      {CursorType::Grabbing, PlatformCursor::ClosedHand},
      {CursorType::NResize, PlatformCursor::ResizeNS},
      {CursorType::EResize, PlatformCursor::ResizeEW},
      {CursorType::SResize, PlatformCursor::ResizeNS},
      {CursorType::WResize, PlatformCursor::ResizeEW},
      {CursorType::NEResize, PlatformCursor::ResizeNESW},
      {CursorType::NWResize, PlatformCursor::ResizeNWSE},
      {CursorType::SEResize, PlatformCursor::ResizeNWSE},
      {CursorType::SWResize, PlatformCursor::ResizeNESW},
      {CursorType::ColResize, PlatformCursor::ResizeEW},
      {CursorType::RowResize, PlatformCursor::ResizeNS},
      {CursorType::ZoomIn, PlatformCursor::ZoomIn},
      {CursorType::ZoomOut, PlatformCursor::ZoomOut},
      {CursorType::ContextMenu, PlatformCursor::ContextMenu},
      {CursorType::Progress, PlatformCursor::Progress},
      {CursorType::Cell, PlatformCursor::Crosshair},
      {CursorType::VerticalText, PlatformCursor::VerticalIBeam},
      {CursorType::Alias, PlatformCursor::Alias},
      {CursorType::Copy, PlatformCursor::Copy},
      {CursorType::NoDrop, PlatformCursor::NotAllowed},
      {CursorType::AllScroll, PlatformCursor::ResizeAll},
      {CursorType::EWResize, PlatformCursor::ResizeEW},
      {CursorType::NSResize, PlatformCursor::ResizeNS},
      {CursorType::NESWResize, PlatformCursor::ResizeNESW},
      {CursorType::NWSEResize, PlatformCursor::ResizeNWSE},
  }};

  const std::size_t index = static_cast<std::size_t>(type);
  if (index < kMappings.size() && kMappings[index].first == type) {
    return kMappings[index].second;
  }
  for (const auto& [cursorType, platformCursor] : kMappings) {
    if (cursorType == type) {
      return platformCursor;
    }
  }
  UTILS_UNREACHABLE();  // LCOV_EXCL_LINE
}

}  // namespace donner::svg
