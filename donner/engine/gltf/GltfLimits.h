#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace donner::engine {

/// Resource limits enforced before memory allocation while loading untrusted glTF 2.0 / GLB data.
struct GltfLimits {
  std::size_t maxInputBytes = 32u * 1024u * 1024u;         //!< Max encoded GLB or glTF bytes.
  std::size_t maxJsonBytes = 8u * 1024u * 1024u;           //!< Max JSON chunk/document bytes.
  std::size_t maxJsonDepth = 64u;                          //!< Max JSON container nesting depth.
  std::size_t maxJsonNodes = 200000u;                      //!< Max total JSON nodes.
  std::size_t maxJsonStringBytes = 8u * 1024u * 1024u;     //!< Max bytes per JSON string.
  std::size_t maxTotalStringBytes = 32u * 1024u * 1024u;   //!< Max total JSON string bytes.
  std::size_t maxObjectMembers = 8192u;                    //!< Max members per JSON object.
  std::size_t maxArrayElements = 65536u;                   //!< Max elements per JSON array.
  std::size_t maxBuffers = 64u;                            //!< Max glTF buffers.
  std::size_t maxBufferBytes = 32u * 1024u * 1024u;        //!< Max bytes per buffer.
  std::size_t maxTotalBufferBytes = 64u * 1024u * 1024u;   //!< Max total bytes across buffers.
  std::size_t maxBufferViews = 4096u;                      //!< Max buffer views.
  std::size_t maxAccessors = 4096u;                        //!< Max accessors.
  std::size_t maxSparseCount = 65536u;                     //!< Max sparse overrides per accessor.
  std::size_t maxMeshes = 1024u;                           //!< Max meshes.
  std::size_t maxPrimitivesPerMesh = 64u;                  //!< Max primitives per mesh.
  std::size_t maxTotalPrimitives = 4096u;                  //!< Max primitives across all meshes.
  std::size_t maxVerticesPerPrimitive = 262144u;           //!< Max vertices in one primitive.
  std::size_t maxTotalVertices = 1048576u;                 //!< Max total vertices across meshes.
  std::size_t maxIndicesPerPrimitive = 1048576u;           //!< Max indices in one primitive.
  std::size_t maxTotalIndices = 4194304u;                  //!< Max total indices across meshes.
  std::size_t maxMaterials = 1024u;                        //!< Max materials.
  std::size_t maxTextures = 512u;                          //!< Max textures.
  std::size_t maxSamplers = 512u;                          //!< Max texture samplers.
  std::size_t maxImages = 512u;                            //!< Max images.
  std::uint32_t maxImageDimension = 4096u;                 //!< Max width or height per image.
  std::size_t maxImageDecodedBytes = 16u * 1024u * 1024u;  //!< Max RGBA bytes for one image.
  std::size_t maxTotalImageDecodedBytes = 64u * 1024u * 1024u;  //!< Max RGBA bytes total.
  std::size_t maxNodes = 4096u;                                 //!< Max scene graph nodes.
  std::size_t maxNodeDepth = 64u;                               //!< Max node tree depth.
  std::size_t maxSkins = 128u;                                  //!< Max skins.
  std::size_t maxJointsPerSkin = 256u;                          //!< Max joints per skin.
  std::size_t maxAnimations = 256u;                             //!< Max animations.
  std::size_t maxAnimationSamplers = 2048u;                     //!< Max total animation samplers.
  std::size_t maxAnimationChannels = 2048u;                     //!< Max total animation channels.
  std::size_t maxAnimationKeyframes = 65536u;                   //!< Max keyframes in one sampler.
  std::size_t maxTotalAnimationKeyframes = 262144u;  //!< Max total keyframes across asset.
  std::size_t maxScenes = 64u;                       //!< Max scenes.
  std::size_t maxUriBytes = 1024u;                   //!< Max bytes for a relative file URI.
};

/// Options controlling how \ref GltfImporter loads an asset.
struct GltfLoadOptions {
  GltfLimits limits;                    //!< Untrusted-input resource limits.
  bool allowExternalFiles = false;      //!< Allow reading relative files beside a `.gltf` file.
  std::filesystem::path baseDirectory;  //!< Base directory for relative files when allowed.
  bool decodeImages = true;             //!< Decode PNG/JPEG images into RGBA8 pixel buffers.
  bool computeMissingNormals = true;    //!< Compute smooth vertex normals when `NORMAL` is absent.
};

}  // namespace donner::engine
