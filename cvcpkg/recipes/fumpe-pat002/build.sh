#!/bin/bash
# FUMPE patient 002 as a data package: see ../_common/fumpe/fumpe-package.sh.
set -euo pipefail
CASE=002
FILE_ID=11449649
SHA256=2b74b9ee960c796e64daf47331d078ce1f20313285793440f1e016c421a07a89
SLICES=185
# shellcheck source=../_common/fumpe/fumpe-package.sh
. "$(dirname "$0")/../_common/fumpe/fumpe-package.sh"
