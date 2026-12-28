#include "donner/base/ipc/IpcError.h"

#include "donner/base/Utils.h"

namespace donner::ipc {

std::ostream& operator<<(std::ostream& os, IpcErrorCode code) {
  switch (code) {
    case IpcErrorCode::IncompleteFrame: return os << "IncompleteFrame";
    case IpcErrorCode::BadMagic: return os << "BadMagic";
    case IpcErrorCode::UnsupportedVersion: return os << "UnsupportedVersion";
    case IpcErrorCode::UnknownMessageType: return os << "UnknownMessageType";
    case IpcErrorCode::TruncatedField: return os << "TruncatedField";
    case IpcErrorCode::TrailingBytes: return os << "TrailingBytes";
    case IpcErrorCode::LimitExceeded: return os << "LimitExceeded";
    case IpcErrorCode::InvalidValue: return os << "InvalidValue";
  }

  UTILS_UNREACHABLE();
}

std::ostream& operator<<(std::ostream& os, const IpcError& error) {
  os << error.code;
  if (!error.field.empty()) {
    os << " in field '" << error.field << "'";
  }
  return os << " at byte " << error.offset << ": got " << error.actual << ", expected "
            << error.expected;
}

}  // namespace donner::ipc
