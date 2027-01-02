#pragma once
/// @file

#include <cstdint>
#include <string_view>
#include <variant>
#include <vector>

namespace donner::svg {

/// Error codes for resource loading.
enum class ResourceLoaderError : uint8_t {
  NotFound,          //!< File not found.
  SandboxViolation,  //!< File access violation, such as attempting to access a file outside the
                     //!< sandbox.
  TooLarge,          //!< Resource exceeds the configured byte limit.
};

/// Convert a resource-loader error to a stable human-readable string.
inline std::string_view ToString(ResourceLoaderError error) {
  switch (error) {
    case ResourceLoaderError::NotFound: return "not found";
    case ResourceLoaderError::SandboxViolation: return "sandbox violation";
    case ResourceLoaderError::TooLarge: return "resource too large";
  }

  return "unknown resource error";
}

/**
 * Interface for loading external resources: images, SVG files that `<use>` elements refer to or
 * whose gradients `fill` and `stroke` use, style sheets and fonts. To load files from the local
 * filesystem, use \ref SandboxedFileResourceLoader.
 */
class ResourceLoaderInterface {
public:
  /// Default constructor.
  ResourceLoaderInterface() = default;

  ResourceLoaderInterface(const ResourceLoaderInterface&) = delete;
  ResourceLoaderInterface& operator=(const ResourceLoaderInterface&) = delete;
  ResourceLoaderInterface(ResourceLoaderInterface&&) = delete;
  ResourceLoaderInterface& operator=(ResourceLoaderInterface&&) = delete;

  /// Destructor.
  virtual ~ResourceLoaderInterface() = default;

  /**
   * Fetch external resource from a given URL.
   *
   * The URL is all that this call receives. It does not tell which element or property needs the
   * resource, or in which request mode: a gradient in another file is requested in the same way as
   * a file for `<use>` or an image. A loader that applies a policy, such as the same-origin rule of
   * a browser, has to decide from the URL. A document keeps the answer, also an error, for later
   * references.
   *
   * @param url URL of the external resource.
   * @returns A vector containing the fetched data, or \c std::nullopt if the resource could not be
   * loaded.
   */
  virtual std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) = 0;
};

}  // namespace donner::svg
