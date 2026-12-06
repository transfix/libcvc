#!/bin/bash
# Shared by the fumpe-patNNN data recipes (recipes/fumpe-pat*/build.sh): fetch one FUMPE case and
# the ground truth from figshare, check their sha256s, open the RARs with `cmake -E tar` (CMake's
# bundled libarchive reads RAR; cmake comes from cvcpkg, as cvc-cli does), convert them with
# `cvc import`, and stage share/fumpe-patNNN/ (ct.rawiv, mask.rawiv, ct.json,
# PROVENANCE.md). A build.sh sets CASE, FILE_ID, SHA256 and SLICES, then sources this.
#
# Research use only, not for clinical use: PROVENANCE.md says so, with the citation and CC BY 4.0.
set -euo pipefail

: "${CASE:?}" "${FILE_ID:?}" "${SHA256:?}" "${SLICES:?}"
GT_ID=11450048
GT_SHA256=b31649d0afbd6f7ef5599d062791b31d02af71b468eb8c060f3dbec7322ebae8
name="fumpe-pat${CASE}"
dst="$CVC_INSTALL_DIR/share/$name"
work="${CVC_BUILD_DIR:-$(mktemp -d)}/fumpe"
mkdir -p "$dst" "$work"

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }
fetch() { # fetch URL FILE SHA256
  curl -fsSL --retry 5 --retry-all-errors --retry-delay 5 -o "$2" "$1"
  local got
  got=$(sha256 "$2")
  [ "$got" = "$3" ] || { echo "$name: $1 has sha256 $got, expected $3" >&2; exit 1; }
}
fetch "https://ndownloader.figshare.com/files/$FILE_ID" "$work/PAT$CASE.rar" "$SHA256"
fetch "https://ndownloader.figshare.com/files/$GT_ID" "$work/GroundTruth.rar" "$GT_SHA256"

command -v cmake >/dev/null || { echo "$name: needs cmake (its libarchive opens RAR), not found" >&2; exit 1; }
(cd "$work" && cmake -E tar xf "PAT$CASE.rar" && cmake -E tar xf GroundTruth.rar "label-edited/PAT$CASE.mat")

cvc import "$work/PAT$CASE" -o "$dst/ct.rawiv" --voxels stored
cvc import "$work/label-edited/PAT$CASE.mat" --variable Mask --like "$work/PAT$CASE" -o "$dst/mask.rawiv"
printf '{"ct": "ct.rawiv", "mask": "mask.rawiv", "ct_values": "DICOM stored values", "rescale_slope": 1, "rescale_intercept": -1024, "units_after_rescale": "HU", "source": "FUMPE patient %s, CC BY 4.0, https://doi.org/10.6084/m9.figshare.c.4107803.v1"}\n' "$CASE" > "$dst/ct.json"
sed -e "s/@NAME@/$name/g" -e "s/@CASE@/$CASE/g" -e "s/@FILE_ID@/$FILE_ID/g" -e "s/@SHA256@/$SHA256/g" \
    -e "s/@SLICES@/$SLICES/g" "$(dirname "${BASH_SOURCE[0]}")/PROVENANCE.md.in" > "$dst/PROVENANCE.md"

# Guard: 512 x 512 x SLICES voxels plus the 68-byte rawiv header, 2 bytes each for the CT and 1 for
# the mask.
want_ct=$((512 * 512 * SLICES * 2 + 68)) want_mask=$((512 * 512 * SLICES + 68))
[ "$(wc -c < "$dst/ct.rawiv")" -eq "$want_ct" ] || { echo "$name: ct.rawiv is not $want_ct bytes" >&2; exit 1; }
[ "$(wc -c < "$dst/mask.rawiv")" -eq "$want_mask" ] || { echo "$name: mask.rawiv is not $want_mask bytes" >&2; exit 1; }
echo "$name: staged ct.rawiv, mask.rawiv, ct.json, PROVENANCE.md -> $dst"
