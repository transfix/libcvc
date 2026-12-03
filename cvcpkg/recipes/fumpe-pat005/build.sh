#!/bin/bash
# FUMPE patient 005 as a data package: see ../_common/fumpe/fumpe-package.sh.
set -euo pipefail
CASE=005
FILE_ID=11449676
SHA256=321d81e2d655c677cf4eebdea8cb9fce3d71033e880f4626f34eec59b58f02f0
SLICES=217
# shellcheck source=../_common/fumpe/fumpe-package.sh
. "$(dirname "$0")/../_common/fumpe/fumpe-package.sh"
