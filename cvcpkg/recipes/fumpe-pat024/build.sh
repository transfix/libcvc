#!/bin/bash
# FUMPE patient 024 as a data package: see ../_common/fumpe/fumpe-package.sh.
set -euo pipefail
CASE=024
FILE_ID=11449925
SHA256=a3772c616f10e9ab1126ef8d329212926386b08c66568f912b31faa4913c7acb
SLICES=139
# shellcheck source=../_common/fumpe/fumpe-package.sh
. "$(dirname "$0")/../_common/fumpe/fumpe-package.sh"
