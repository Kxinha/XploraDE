#!/bin/bash
# Run a command inside the isolated dev container with the repo mounted at /proj.
# Usage: tests/dev.sh 'command'
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
exec podman run --rm --shm-size=1g --network=none --userns=keep-id \
  -v "$ROOT":/proj:Z -w /proj -e HOME=/tmp \
  localhost/xplora-de-dev bash -c "$1"
