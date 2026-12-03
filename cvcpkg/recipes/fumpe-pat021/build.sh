#!/bin/bash
# FUMPE patient 021 as a data package: see ../_common/fumpe/fumpe-package.sh.
set -euo pipefail
CASE=021
FILE_ID=11449907
SHA256=af3c1f1ba268d01981d42f6f21a946959fda11f2bbaac614fb45b423ece33fd5
SLICES=217
# shellcheck source=../_common/fumpe/fumpe-package.sh
. "$(dirname "$0")/../_common/fumpe/fumpe-package.sh"
