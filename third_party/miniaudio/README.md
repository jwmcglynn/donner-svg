# miniaudio

Pinned single-header audio library from upstream release `0.11.26`.

- Upstream: <https://github.com/mackron/miniaudio>
- Release tag: `0.11.26`
- Archive URL: <https://github.com/mackron/miniaudio/archive/refs/tags/0.11.26.tar.gz>
- Archive SHA-256: `838ba55a21c9142adf7b76bdc4351e5cd8b7ae128f46b25ec25f94ae9969c600`
- `miniaudio.h` SHA-256: `6b376c7fbb1352ba1e0e432ab66069b335ea9405e45cb6c30b97ef0f3c9c3e0e`
- `extras/stb_vorbis.c` SHA-256: `4c7cb2ff1f7011e9d67950446b7eb9ca044f2e464d76bfbb0b84dd2e23e65636`
- License: Dual-licensed under Public Domain (Unlicense) or MIT No Attribution (`LICENSE`); bundled `stb_vorbis.c` is dual-licensed under Public Domain or MIT.

## Build notes

Compiled in `miniaudio_impl.c` with `stb_vorbis.c` enabled for OGG Vorbis decoding alongside miniaudio's built-in WAV and MP3 decoders. Unused high-level subsystems (FLAC, encoding, engine, node graph, resource manager, generation) are disabled. Emscripten builds disable `MA_NO_DEVICE_IO` and `MA_NO_THREADING` so browser output is driven by the Web Audio backend.
