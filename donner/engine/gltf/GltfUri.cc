#include "donner/engine/gltf/GltfUri.h"

#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <fstream>
#endif

#include "donner/base/Utf8.h"
#include "donner/base/encoding/UrlDecode.h"
#include "donner/base/parser/DataUrlParser.h"

namespace donner::engine::details {
namespace {

bool StartsWithDataScheme(std::string_view uri) {
  if (uri.size() < 5u) {
    return false;
  }
  return (uri[0] == 'd' || uri[0] == 'D') && (uri[1] == 'a' || uri[1] == 'A') &&
         (uri[2] == 't' || uri[2] == 'T') && (uri[3] == 'a' || uri[3] == 'A') && uri[4] == ':';
}

bool IsDisallowedChar(char ch) {
  const auto u = static_cast<unsigned char>(ch);
  return u < 0x20u || ch == '\\' || ch == '?' || ch == '#';
}

bool HasDisallowedRelativeChars(std::string_view text) {
  if (text.empty() || text.front() == '/' || text.front() == '\\' || text.back() == '/') {
    return true;
  }
  if (text.size() >= 2u && std::isalpha(static_cast<unsigned char>(text[0])) != 0 &&
      text[1] == ':') {
    return true;
  }
  for (const char ch : text) {
    if (IsDisallowedChar(ch)) {
      return true;
    }
  }
  return false;
}

bool SplitSafeRelativeSegments(std::string_view decodedPath, std::vector<std::string>& segments) {
  if (HasDisallowedRelativeChars(decodedPath)) {
    return false;
  }
  std::size_t pos = 0u;
  while (pos < decodedPath.size()) {
    const std::size_t slash = decodedPath.find('/', pos);
    const std::size_t end = (slash == std::string_view::npos) ? decodedPath.size() : slash;
    const std::string_view part = decodedPath.substr(pos, end - pos);
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
    segments.emplace_back(part);
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1u;
  }
  return !segments.empty();
}

ByteLoadResult ParseDataUriBytes(std::string_view uri, std::size_t maxBytes) {
  // INVARIANT: Bound encoded URI length before DataUrlParser allocates or decodes base64.
  const std::size_t maxEncoded = (maxBytes <= (std::numeric_limits<std::size_t>::max() - 256u) / 2u)
                                     ? (maxBytes * 2u + 256u)
                                     : std::numeric_limits<std::size_t>::max();
  if (uri.size() > maxEncoded) {
    return GltfError{GltfError::Code::LimitExceeded, "Data URI exceeds size limit"};
  }

  donner::parser::DataUrlParser::Options parseOptions;
  parseOptions.maximumInputSize = maxEncoded;
  auto parsed = donner::parser::DataUrlParser::Parse(uri, parseOptions);
  if (const auto* err = std::get_if<donner::parser::DataUrlParserError>(&parsed)) {
    const GltfError::Code code = (*err == donner::parser::DataUrlParserError::InputTooLarge)
                                     ? GltfError::Code::LimitExceeded
                                     : GltfError::Code::InvalidBuffer;
    return GltfError{code, std::string(donner::parser::ToString(*err))};
  }
  auto& result = std::get<donner::parser::DataUrlParser::Result>(parsed);
  if (result.kind != donner::parser::DataUrlParser::Result::Kind::Data) {
    return GltfError{GltfError::Code::ExternalUriRefused, "Expected data URI payload"};
  }
  auto bytes = std::move(std::get<std::vector<std::uint8_t>>(result.payload));
  if (bytes.size() > maxBytes) {
    return GltfError{GltfError::Code::LimitExceeded, "Decoded data URI exceeds buffer limit"};
  }
  return bytes;
}

#ifndef _WIN32

struct ScopedFd {
  int fd = -1;

  ~ScopedFd() {
    if (fd >= 0) {
      ::close(fd);
    }
  }

  ScopedFd() = default;
  explicit ScopedFd(int handle) : fd(handle) {}
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  ScopedFd(ScopedFd&& other) noexcept : fd(other.fd) { other.fd = -1; }
  ScopedFd& operator=(ScopedFd&& other) noexcept {
    if (this != &other) {
      if (fd >= 0) {
        ::close(fd);
      }
      fd = other.fd;
      other.fd = -1;
    }
    return *this;
  }
};

ByteLoadResult ReadFdBounded(int fd, std::size_t maxBytes) {
  struct stat st{};
  if (::fstat(fd, &st) != 0) {
    return GltfError{GltfError::Code::FileReadFailed, "Failed to stat file"};
  }
  if (!S_ISREG(st.st_mode)) {
    return GltfError{GltfError::Code::ExternalUriRefused, "Target path is not a regular file"};
  }
  if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > maxBytes) {
    return GltfError{GltfError::Code::LimitExceeded, "File size exceeds configured limit"};
  }

  const auto expectedSize = static_cast<std::size_t>(st.st_size);
  std::vector<std::uint8_t> buffer(expectedSize);
  std::size_t totalRead = 0u;
  while (totalRead < expectedSize) {
    const ssize_t n = ::read(fd, buffer.data() + totalRead, expectedSize - totalRead);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return GltfError{GltfError::Code::FileReadFailed, "Failed while reading file"};
    }
    if (n == 0) {
      break;
    }
    totalRead += static_cast<std::size_t>(n);
  }
  buffer.resize(totalRead);

  std::uint8_t extra = 0u;
  const ssize_t probe = ::read(fd, &extra, 1u);
  if (probe > 0) {
    return GltfError{GltfError::Code::LimitExceeded, "File grew past configured limit while read"};
  }
  return buffer;
}

ByteLoadResult OpenRelativeFileUnderBase(const std::filesystem::path& baseDir,
                                         const std::vector<std::string>& segments,
                                         std::size_t maxBytes) {
  ScopedFd dirFd(::open(baseDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (dirFd.fd < 0) {
    return GltfError{GltfError::Code::FileReadFailed, "Failed to open glTF base directory"};
  }
  for (std::size_t i = 0u; i + 1u < segments.size(); ++i) {
    // INVARIANT: O_NOFOLLOW prevents directory symlinks from escaping the base directory.
    ScopedFd nextDir(
        ::openat(dirFd.fd, segments[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (nextDir.fd < 0) {
      const GltfError::Code code =
          (errno == ELOOP) ? GltfError::Code::ExternalUriRefused : GltfError::Code::FileReadFailed;
      return GltfError{code, "Failed to traverse relative subdirectory"};
    }
    dirFd = std::move(nextDir);
  }
  ScopedFd fileFd(::openat(dirFd.fd, segments.back().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
  if (fileFd.fd < 0) {
    const GltfError::Code code =
        (errno == ELOOP) ? GltfError::Code::ExternalUriRefused : GltfError::Code::FileReadFailed;
    return GltfError{code, "Failed to open relative glTF resource file"};
  }
  return ReadFdBounded(fileFd.fd, maxBytes);
}

#else

ByteLoadResult OpenRelativeFileUnderBase(const std::filesystem::path& baseDir,
                                         const std::vector<std::string>& segments,
                                         std::size_t maxBytes) {
  std::error_code ec;
  const std::filesystem::path canonicalBase = std::filesystem::weakly_canonical(baseDir, ec);
  if (ec) {
    return GltfError{GltfError::Code::FileReadFailed, "Failed to resolve base directory"};
  }
  std::filesystem::path candidate = canonicalBase;
  for (const std::string& seg : segments) {
    candidate /= seg;
  }
  const std::filesystem::path canonicalTarget = std::filesystem::canonical(candidate, ec);
  if (ec) {
    return GltfError{GltfError::Code::FileReadFailed, "Failed to resolve relative resource path"};
  }
  auto baseIt = canonicalBase.begin();
  auto targetIt = canonicalTarget.begin();
  for (; baseIt != canonicalBase.end() && targetIt != canonicalTarget.end(); ++baseIt, ++targetIt) {
    if (*baseIt != *targetIt) {
      return GltfError{GltfError::Code::ExternalUriRefused, "Relative path escaped base directory"};
    }
  }
  if (baseIt != canonicalBase.end()) {
    return GltfError{GltfError::Code::ExternalUriRefused, "Relative path escaped base directory"};
  }
  return ReadBoundedRegularFile(canonicalTarget, maxBytes);
}

#endif

}  // namespace

ByteLoadResult ReadBoundedRegularFile(const std::filesystem::path& path, std::size_t maxBytes) {
#ifndef _WIN32
  ScopedFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (fd.fd < 0) {
    return GltfError{GltfError::Code::FileReadFailed, "Failed to open file"};
  }
  return ReadFdBounded(fd.fd, maxBytes);
#else
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return GltfError{GltfError::Code::FileReadFailed, "Path is not a regular file"};
  }
  const auto fileSize = std::filesystem::file_size(path, ec);
  if (ec || fileSize > maxBytes) {
    return GltfError{GltfError::Code::LimitExceeded, "File size exceeds configured limit"};
  }
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    return GltfError{GltfError::Code::FileReadFailed, "Failed to open file"};
  }
  std::vector<std::uint8_t> data(static_cast<std::size_t>(fileSize));
  if (!data.empty()) {
    file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!file.good()) {
      return GltfError{GltfError::Code::FileReadFailed, "Failed to read file"};
    }
  }
  return data;
#endif
}

ByteLoadResult LoadGltfUriBytes(std::string_view uri, const GltfLoadOptions& options,
                                std::size_t maxBytes) {
  if (StartsWithDataScheme(uri)) {
    return ParseDataUriBytes(uri, maxBytes);
  }
  if (uri.size() > options.limits.maxUriBytes) {
    return GltfError{GltfError::Code::ExternalUriRefused, "URI exceeds maxUriBytes"};
  }
  if (!donner::Utf8::IsValidString(uri)) {
    return GltfError{GltfError::Code::ExternalUriRefused, "URI is not valid UTF-8"};
  }

  std::string_view schemeProbe = uri;
  if (donner::SplitUrlScheme(schemeProbe).has_value()) {
    return GltfError{GltfError::Code::ExternalUriRefused, "External URI scheme is not permitted"};
  }
  if (!options.allowExternalFiles || options.baseDirectory.empty()) {
    return GltfError{GltfError::Code::ExternalUriRefused, "External file URIs are disabled"};
  }

  const std::vector<std::uint8_t> decodedBytes = donner::UrlDecode(uri);
  const std::string_view decoded(reinterpret_cast<const char*>(decodedBytes.data()),
                                 decodedBytes.size());
  if (!donner::Utf8::IsValidString(decoded)) {
    return GltfError{GltfError::Code::ExternalUriRefused, "Decoded URI is not valid UTF-8"};
  }
  std::vector<std::string> segments;
  if (!SplitSafeRelativeSegments(decoded, segments)) {
    return GltfError{GltfError::Code::ExternalUriRefused,
                     "URI must be a safe relative path within the glTF directory"};
  }
  return OpenRelativeFileUnderBase(options.baseDirectory, segments, maxBytes);
}

}  // namespace donner::engine::details
