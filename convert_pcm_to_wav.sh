#!/usr/bin/env bash

set -euo pipefail

INPUT_DIR="${1:-batch_out}"
OUTPUT_DIR="${2:-$INPUT_DIR/wav}"
SAMPLE_RATE="${3:-16000}"
CHANNELS="${4:-1}"
SAMPLE_FMT="${5:-s16le}"

if ! command -v ffmpeg >/dev/null 2>&1; then
  echo "Error: ffmpeg not found in PATH." >&2
  exit 1
fi

if [[ ! -d "$INPUT_DIR" ]]; then
  echo "Error: input directory does not exist: $INPUT_DIR" >&2
  exit 1
fi

shopt -s nullglob
pcm_files=("$INPUT_DIR"/*.pcm)
shopt -u nullglob

if [[ ${#pcm_files[@]} -eq 0 ]]; then
  echo "Error: no .pcm files found under $INPUT_DIR" >&2
  exit 1
fi

mkdir -p "$OUTPUT_DIR"

converted=0
for pcm_file in "${pcm_files[@]}"; do
  base_name="$(basename "$pcm_file")"
  wav_name="${base_name%.pcm}.wav"
  wav_path="$OUTPUT_DIR/$wav_name"

  ffmpeg -y \
    -f "$SAMPLE_FMT" \
    -ar "$SAMPLE_RATE" \
    -ac "$CHANNELS" \
    -i "$pcm_file" \
    "$wav_path" \
    >/dev/null 2>&1

  echo "Converted: $pcm_file -> $wav_path"
  converted=$((converted + 1))
done

echo "Done. Converted $converted file(s) to WAV."
echo "Parameters: sample_rate=$SAMPLE_RATE channels=$CHANNELS sample_fmt=$SAMPLE_FMT"
