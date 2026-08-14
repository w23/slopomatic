#!/usr/bin/env bash
# Configure, build and run the test suite.
#
#   scripts/test.sh                  everything, ASan+UBSan
#   scripts/test.sh -R unit          only tests matching a regex
#   scripts/test.sh -L integration   only a label (unit | integration)
#   SLOP_SANITIZER=thread scripts/test.sh -L integration
#                                    the threading paths under TSan
#   SLOP_SANITIZER=none scripts/test.sh
#                                    no sanitizers, for speed
#
# Any further arguments are passed straight to ctest.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SANITIZER="${SLOP_SANITIZER:-address}"
BUILD="${SLOP_BUILD_DIR:-$ROOT/build-test-$SANITIZER}"

# Windowed builds pull SDL3 from source, which is slow and adds nothing to most
# runs. Opt in with SLOP_WITH_WINDOWED=1 to also cover the slopomatic binary.
WINDOWED="${SLOP_WITH_WINDOWED:-OFF}"
[ "$WINDOWED" = "1" ] && WINDOWED=ON

cmake -S "$ROOT" -B "$BUILD" -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DSLOP_SANITIZER="$SANITIZER" \
  -DSLOP_BUILD_TESTS=ON \
  -DSLOP_BUILD_WINDOWED="$WINDOWED" >/dev/null

cmake --build "$BUILD" 2>&1 | grep -viE 'validity error|WARNING: XML|^\*+$' || true

# TSan cannot cope with the address-space randomisation recent kernels use and
# dies with "unexpected memory mapping". setarch turns it off for the children
# without needing root.
LAUNCH=()
if [ "$SANITIZER" = "thread" ] && command -v setarch >/dev/null; then
  LAUNCH=(setarch --addr-no-randomize)
fi

# --timeout is a backstop: every test also carries its own TIMEOUT property, so
# a hang fails the suite instead of blocking it forever.
"${LAUNCH[@]}" ctest --test-dir "$BUILD" --output-on-failure --timeout 180 "$@"
