#!/usr/bin/env bash
set -euo pipefail

binary="$1"
out_wav="${TEST_TMPDIR}/rendered.wav"
script_file="${TEST_TMPDIR}/events.txt"

cat >"${script_file}" <<'EOF'
sample_rate 48000
duration 0.25
tone intro 440 0.08 0.4
tone loop 880 0.08 0.6
tone hit 660 0.05 0.5
music 0.0 intro loop gain=0.5
play 0.05 hit group=effects gain=0.8 pan=-0.5
stop_music 0.20 fade_out=0.05
EOF

"${binary}" --events "${script_file}" --output "${out_wav}"

if [[ ! -s "${out_wav}" ]]; then
  echo "audio_render did not produce a non-empty WAV file" >&2
  exit 1
fi

# Verify RIFF....WAVE header and expected 48000 * 0.25 * 2 * 2 + 44 = 48044 byte PCM16 stereo size.
size="$(wc -c <"${out_wav}" | tr -d ' ')"
if [[ "${size}" -ne 48044 ]]; then
  echo "Unexpected WAV file size: got ${size}, expected 48044" >&2
  exit 1
fi

header="$(head -c 12 "${out_wav}" | tr -cd 'A-Z')"
if [[ "${header}" != "RIFFWAVE" ]]; then
  echo "Unexpected WAV header magic: ${header}" >&2
  exit 1
fi
