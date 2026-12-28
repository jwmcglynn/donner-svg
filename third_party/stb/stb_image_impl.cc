// Donner's libraries do not use stb_image. tools/svg_suite compiles its header for PNG on its own.
// Keep in sync with the `image` target in third_party/BUILD.stb.
#define STBI_ONLY_JPEG
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
