// Donner uses stb_image only for JPEG: ImageLoader has other decoders for the remaining formats.
// Keep in sync with the `image` target in third_party/BUILD.stb.
#define STBI_ONLY_JPEG
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
