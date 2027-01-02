# Donner Engine (work in progress)

Experimental game engine libraries on top of Donner's SVG renderer. This branch is a development
branch: its parts are meant to be split into separate pull requests against `main` after review.
The interfaces may change at any time.

| Folder      | Contents                                                                     |
| ----------- | ---------------------------------------------------------------------------- |
| `core`      | Game loop, random numbers, world, input and systems                          |
| `particles` | Particle effects with a JSON and an SVG attribute form, and a preview tool   |
| `physics2d` | 2D physics on Box2D, character controller, and debug shapes as SVG           |
| `audio`     | Decoder, mixer and outputs, and an offline tool that renders sound to a file |
| `gltf`      | glTF 2.0 importer with limits, and a GLB writer                              |
| `net`       | WebSocket client and two-player turn-based session                           |

Run all tests with `bazel test //donner/engine/...`.
