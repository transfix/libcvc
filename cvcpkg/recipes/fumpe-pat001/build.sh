#!/bin/bash
# FUMPE patient 001 as a data package: see ../_common/fumpe/fumpe-package.sh.
set -euo pipefail
CASE=001
FILE_ID=11449568
SHA256=c8f1ec3e2ec5e55232f6e1fb8ca0b847ca43407d7c2a24c20381566330882bae
SLICES=201
# shellcheck source=../_common/fumpe/fumpe-package.sh
. "$(dirname "$0")/../_common/fumpe/fumpe-package.sh"
