#!/usr/bin/env bash
# Downloads the Nasdaq TotalView-ITCH 5.0 sample day used by this project and
# extracts one symbol from it. Everything goes under data/raw/ (gitignored).
#
# Usage (from the repository root, after building the release preset):
#   data/fetch_itch_sample.sh [SYMBOL]        # default SYMBOL=AAPL
#
# Needs: curl, gzip, shasum. About 4.8 GB download; extraction streams through
# gunzip so the ~15-20 GB uncompressed day is never stored.
set -euo pipefail

SYMBOL="${1:-AAPL}"
FILE="01302019.NASDAQ_ITCH50.gz"
URL="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/${FILE}"
SIZE=4764426091
SHA256="8c97b5b13bc451c012c2466fb7e258da134dab29aa47b67fe7b0088c78e870be"

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
RAW="${ROOT}/data/raw/itch"
EXTRACT="${ROOT}/build/release/apps/itch_extract"

mkdir -p "${RAW}"
cd "${RAW}"

echo "==> downloading ${FILE} (resumable)"
curl -f -C - --retry 5 --retry-delay 10 -o "${FILE}" "${URL}"

echo "==> checking size, gzip integrity (CRC-32) and SHA-256"
actual_size=$(wc -c < "${FILE}" | tr -d ' ')
[[ "${actual_size}" == "${SIZE}" ]] || { echo "size ${actual_size} != ${SIZE}" >&2; exit 1; }
gzip -t "${FILE}"
echo "${SHA256}  ${FILE}" | shasum -a 256 -c -

if [[ ! -x "${EXTRACT}" ]]; then
    echo "build itch_extract first: cmake --preset release && cmake --build --preset release" >&2
    exit 1
fi
echo "==> extracting ${SYMBOL} -> ${RAW}/${SYMBOL}.itch"
gunzip -c "${FILE}" | "${EXTRACT}" "${SYMBOL}" > "${SYMBOL}.itch"
ls -l "${SYMBOL}.itch"
