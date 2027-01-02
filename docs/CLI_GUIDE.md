# CVC Command-Line Interface Guide

The `cvc` command is a unified CLI that consolidates all of libcvc's
volume processing, geometry manipulation, meshing, distributed state,
and script execution into a single tool with subcommands.

## Table of Contents

- [Installation](#installation)
- [Quick Start](#quick-start)
- [Command Reference](#command-reference)
- [Working with Volume Data](#working-with-volume-data)
  - [Inspecting Files](#inspecting-files)
  - [Format Conversion](#format-conversion)
  - [Volume Arithmetic](#volume-arithmetic)
  - [Volume Transforms](#volume-transforms)
  - [Comparing Volumes (SSIM)](#comparing-volumes-ssim)
  - [Material Classes (EM)](#material-classes-em)
  - [Image I/O](#image-io)
- [Working with Geometry](#working-with-geometry)
  - [Signed Distance Fields (SDF)](#signed-distance-fields-sdf)
  - [Isosurface Extraction](#isosurface-extraction)
  - [Volumetric Meshing](#volumetric-meshing)
  - [Layer Meshing](#layer-meshing)
- [End-to-End Pipelines](#end-to-end-pipelines)
- [State Tree](#state-tree)
- [Script Execution (state_exec)](#script-execution-state_exec)
- [Distributed State Server](#distributed-state-server)
  - [Standalone Server](#standalone-server)
  - [Forming a Cluster](#forming-a-cluster)
  - [Subtree Delegation](#subtree-delegation)
  - [Authentication and TLS](#authentication-and-tls)
  - [Cluster Health Monitoring](#cluster-health-monitoring)
- [Build Options](#build-options)

---

## Installation

`cvc` is built automatically as part of libcvc:

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build . -j$(nproc)
# The binary is at build/bin/cvc
```

To install system-wide:

```bash
sudo cmake --install .
# Now available as: cvc
```

## Quick Start

```bash
# Generate a test mesh (Stanford bunny)
cvc bunny -o bunny.off

# Inspect the geometry
cvc info bunny.off

# Compute a signed distance field
cvc sdf -i bunny.off -o bunny_sdf.rawiv -d 64,64,64

# Extract an isosurface at the zero level set
cvc iso -i bunny_sdf.rawiv -o reconstructed.off -v 0.0

# Run a state_exec expression
cvc exec -e '(+ 1 2 3)'
```

## Command Reference

Run `cvc --help` for the full list, or `cvc <command> --help` for
details on any command.

| Category | Command | Description |
|----------|---------|-------------|
| **File Info** | `info` | Display file metadata (volume or geometry) |
| | `stats` | Compute volume statistics (min, max, mean, std) |
| **Conversion** | `copy` | Copy/convert files (auto-detects type) |
| | `convert` | Convert volume format or voxel type |
| **Geometry** | `sdf` | Compute signed distance field from geometry |
| | `iso` | Extract isosurface from volume |
| | `tetrahedralize` | Extract tetrahedral mesh from volume |
| | `hexahedralize` | Extract hexahedral mesh from volume |
| | `tetrahedralize2` | Extract dual-tet (tet2) mesh from volume |
| | `layer-mesh` | Mesh the layer between two isosurfaces |
| **Vol Arithmetic** | `add` | Add two volumes element-wise |
| | `subtract` | Subtract two volumes element-wise |
| | `scale` | Multiply volume by scalar |
| | `normalize` | Remap voxel values to [min, max] |
| | `clip` | Zero voxels above threshold |
| | `negate` | Negate all voxel values |
| | `mask` | Apply mask volume |
| | `downsample` | Reduce volume resolution |
| **Vol Transform** | `rotate` | Rotate volume around Z-axis |
| **Analysis** | `ssim` | Compute SSIM between two volumes |
| | `materials` | EM material classification: labels, Gaussians and roles |
| **Projection** | `project` | Forward ray projection |
| | `backproject` | Filtered back-projection (FBP) |
| **Image I/O** | `vol2img` | Export volume slices as images |
| | `img2vol` | Import image stack as volume |
| | `import` | A DICOM series or a MATLAB .mat array as a volume |
| | `rgba-merge` | Merge 4 volumes into RGBA |
| **Test Data** | `bunny` | Output Stanford bunny geometry or SDF |
| **State Server** | `serve` | Run headless CVC state server |
| | `cluster-status` | Display cluster health report |
| **State Exec** | `exec` | Run state_exec script |
| | `ps` | List state_exec processes |
| **State** | `state` | Get/set/list state tree values |
| **Worlds** | `terrain` | A generated world's identity: hash a spec, resolve an id, verify a digest; families, splits and sealed sets |

---

## Working with Volume Data

### Inspecting Files

```bash
# Volume metadata (dimensions, type, bounding box)
cvc info data.rawiv

# Geometry metadata (vertex and face counts)
cvc info mesh.off

# Detailed volume statistics
cvc stats data.rawiv
```

### Format Conversion

```bash
# Convert between volume formats
cvc copy input.rawiv output.mrc

# Change voxel type (e.g., float to unsigned char)
cvc convert -i input.rawiv -o output.rawiv -t uchar

# Supported voxel types: uchar, ushort, uint, float, double
```

### Volume Arithmetic

```bash
# Add two volumes element-wise
cvc add -i vol_a.rawiv vol_b.rawiv -o sum.rawiv

# Subtract: result = vol_a - vol_b
cvc subtract -i vol_a.rawiv vol_b.rawiv -o diff.rawiv

# Scale all voxels by a factor
cvc scale -i data.rawiv -o scaled.rawiv -s 2.5

# Normalize to a range
cvc normalize -i data.rawiv -o norm.rawiv --min 0 --max 255

# Clip voxels above a threshold to zero
cvc clip -i data.rawiv -o clipped.rawiv -t 200

# Negate all voxel values
cvc negate -i data.rawiv -o negated.rawiv

# Apply a binary mask
cvc mask -i data.rawiv -m mask.rawiv -o masked.rawiv

# Apply inverse mask (keep voxels where mask is zero)
cvc mask -i data.rawiv -m mask.rawiv -o masked.rawiv --inverse

# Downsample by a factor
cvc downsample -i data.rawiv -o small.rawiv -f 2
```

### Volume Transforms

```bash
# Rotate volume around the Z-axis
cvc rotate -i data.rawiv -o rotated.rawiv -a 45.0
```

### Comparing Volumes (SSIM)

```bash
# Compute structural similarity index
cvc ssim -i original.rawiv -j reconstructed.rawiv

# Save the SSIM error map
cvc ssim -i original.rawiv -j reconstructed.rawiv -o ssim_map.rawiv
```

### Material Classes (EM)

```bash
# A CT in HU: its materials by EM, each named by its mean (air, lung, fat, soft_tissue, contrast,
# bone), the labels volume, and everything as JSON (classes, role ranges, histogram); the role
# labels hold each voxel's role index (0 air .. 6 bone), the same in any scan
cvc materials ct.rawiv labels.rawiv --json materials.json --role-labels roles.rawiv

# Values on another scale: say how to get HU, for the roles ((HU + 1024) / 16 bytes here)
cvc materials ct_bytes.rawiv --hu-slope 16 --hu-intercept -1016

# MR or any other volume: a fixed number of classes, no roles
cvc materials mr.rawiv labels.rawiv --classes 4 --roles none
```

### Image I/O

```bash
# Export volume slices as PNG images
cvc vol2img -i data.rawiv -o slices/ --dir z

# Import image stack as a volume
cvc img2vol -i slices/ -o volume.rawiv

# A DICOM series (a folder of uncompressed little-endian slices): Float rescaled values (CT: HU),
# or the stored values (UChar or UShort) with --voxels stored. The grid is in millimetres from the
# first slice's position for an axial series, slices sorted along the normal (feet first).
cvc import PAT001/ -o ct.rawiv
cvc import PAT001/ -o ct_stored.rawiv --voxels stored

# A MATLAB .mat array (Level 5, compressed or not; not v7.3), onto a DICOM series' grid. Its slices
# are taken in the series' InstanceNumber order (--slice-order grid when they follow the grid).
cvc import masks/PAT001.mat --variable Mask --like PAT001/ -o mask.rawiv

# Merge 4 single-channel volumes into RGBA
cvc rgba-merge -r red.rawiv -g green.rawiv -b blue.rawiv -a alpha.rawiv -o rgba.rawiv
```

---

## Working with Geometry

### Signed Distance Fields (SDF)

Compute a signed distance field from triangle geometry. The SDF
encodes the distance from each grid point to the nearest surface,
with sign indicating inside (negative) vs. outside (positive).

```bash
# Basic SDF at 64³ resolution
cvc sdf -i mesh.off -o sdf.rawiv -d 64,64,64

# Use the v2 algorithm (distance transform, faster for smaller grids)
cvc sdf -i mesh.off -o sdf.rawiv -d 32,32,32 -a v2

# Use the v1 algorithm (octree-based, requires power-of-2 dims ≥ 16)
cvc sdf -i mesh.off -o sdf.rawiv -d 128,128,128 -a v1

# Flip surface normals (inverts inside/outside)
cvc sdf -i mesh.off -o sdf.rawiv -d 64,64,64 --flip-normals

# Specify a custom bounding box
cvc sdf -i mesh.off -o sdf.rawiv -d 64,64,64 \
    --bbox -1,-1,-1,1,1,1
```

**Algorithm comparison:**

| Algorithm | Flag | Min Dim | Best For |
|-----------|------|---------|----------|
| v1 (octree) | `-a v1` | 16 (power of 2) | Large grids (128³+), production |
| v2 (distance transform) | `-a v2` | Any | Small grids, quick previews |

### Isosurface Extraction

Extract a triangle mesh from a volume at a given isovalue:

```bash
# Basic isosurface extraction
cvc iso -i volume.rawiv -o surface.off -v 0.0

# Choose extraction method
cvc iso -i volume.rawiv -o surface.off -v 0.0 -m fastcontouring
cvc iso -i volume.rawiv -o surface.off -v 0.0 -m libisocontour

# With quality improvement (N iterations of smoothing)
cvc iso -i volume.rawiv -o surface.off -v 0.0 -q 5

# Choose normal computation method
cvc iso -i volume.rawiv -o surface.off -v 0.0 -n central-diff
cvc iso -i volume.rawiv -o surface.off -v 0.0 -n bspline-interp

# Interpolate property values from a second volume
cvc iso -i sdf.rawiv -o surface.off -v 0.0 -p property.rawiv
```

**Extraction methods:**

| Method | Flag | Description |
|--------|------|-------------|
| `duallib` | `-m duallib` | Dual contouring library (default) |
| `fastcontouring` | `-m fastcontouring` | Fast contouring |
| `libisocontour` | `-m libisocontour` | ISO contouring library |

**Normal types:**

| Method | Flag | Description |
|--------|------|-------------|
| `bspline-conv` | `-n bspline-conv` | B-spline convolution (default) |
| `central-diff` | `-n central-diff` | Central difference |
| `bspline-interp` | `-n bspline-interp` | B-spline interpolation |

### Volumetric Meshing

Generate tetrahedral or hexahedral volumetric meshes:

```bash
# Tetrahedral mesh
cvc tetrahedralize -i sdf.rawiv -o tet_mesh.off -v 0.0

# Hexahedral mesh
cvc hexahedralize -i sdf.rawiv -o hex_mesh.off -v 0.0

# Dual tetrahedral mesh (TETRA2 element type)
cvc tetrahedralize2 -i sdf.rawiv -o tet2_mesh.off -v 0.0

# With quality improvement
cvc tetrahedralize -i sdf.rawiv -o tet_mesh.off -v 0.0 \
    --improve geo-flow --iterations 10

# With property volume interpolation
cvc tetrahedralize -i sdf.rawiv -o tet_mesh.off -v 0.0 \
    -p property.rawiv
```

**Improvement methods:**

| Method | Flag | Description |
|--------|------|-------------|
| `none` | `--improve none` | No improvement (default) |
| `geo-flow` | `--improve geo-flow` | Geometric flow smoothing |
| `edge-contract` | `--improve edge-contract` | Edge contraction |
| `joe-liu` | `--improve joe-liu` | Joe-Liu method |
| `minimal-vol` | `--improve minimal-vol` | Minimal volume |
| `optimization` | `--improve optimization` | Optimization-based |

### Layer Meshing

Mesh the region between two isosurfaces — useful for shells, cortical
layers, or material boundaries:

```bash
# Mesh the shell between isovalue -0.1 (outer) and 0.1 (inner)
cvc layer-mesh -i sdf.rawiv -o shell.off \
    --isovalue-outer -0.1 --isovalue-inner 0.1

# With quality improvement
cvc layer-mesh -i sdf.rawiv -o shell.off \
    --isovalue-outer -0.5 --isovalue-inner 0.5 \
    --improve geo-flow --iterations 5
```

---

## End-to-End Pipelines

### Geometry → SDF → Isosurface Roundtrip

```bash
# 1. Start with a mesh
cvc bunny -o bunny.off
cvc info bunny.off

# 2. Compute SDF
cvc sdf -i bunny.off -o bunny_sdf.rawiv -d 64,64,64 -a v2
cvc info bunny_sdf.rawiv

# 3. Reconstruct the surface
cvc iso -i bunny_sdf.rawiv -o bunny_reconstructed.off -v 0.0
cvc info bunny_reconstructed.off

# 4. Compare: compute SDF of the reconstruction
cvc sdf -i bunny_reconstructed.off -o recon_sdf.rawiv -d 64,64,64 -a v2

# 5. Measure difference
cvc ssim -i bunny_sdf.rawiv -j recon_sdf.rawiv -o diff_map.rawiv
```

### Volume Processing Pipeline

```bash
# 1. Inspect input data
cvc info scan.mrc
cvc stats scan.mrc

# 2. Normalize
cvc normalize -i scan.mrc -o normalized.rawiv --min 0 --max 1

# 3. Downsample for preview
cvc downsample -i normalized.rawiv -o preview.rawiv -f 2

# 4. Extract isosurface
cvc iso -i normalized.rawiv -o surface.off -v 0.5

# 5. Generate tetrahedral mesh for simulation
cvc tetrahedralize -i normalized.rawiv -o tet_mesh.off -v 0.5 \
    --improve geo-flow --iterations 5
```

### Multi-Material Layer Meshing

```bash
# Compute SDF of a structure
cvc sdf -i structure.off -o sdf.rawiv -d 128,128,128

# Mesh the outer shell (between -0.2 and 0.0)
cvc layer-mesh -i sdf.rawiv -o outer_shell.off \
    --isovalue-outer -0.2 --isovalue-inner 0.0

# Mesh the inner core (between 0.0 and 0.5)
cvc layer-mesh -i sdf.rawiv -o inner_core.off \
    --isovalue-outer 0.0 --isovalue-inner 0.5
```

---

## State Tree

The CVC state tree is a hierarchical key-value store that underpins
the runtime configuration and data flow in libcvc and volrover3.

```bash
# Set a value
cvc state set scene.camera.x 1.5

# Get a value
cvc state get scene.camera.x

# List children of a node
cvc state list scene.camera

# Export the entire tree as JSON
cvc state json

# Export a subtree as JSON (keys are paths relative to it: "camera.x", not "scene.camera.x")
cvc state json scene

# Delete a value
cvc state delete scene.camera.x
```

---

## Script Execution (state_exec)

`cvc exec` runs programs written in state_exec, a Scheme-like language
that can read and write the CVC state tree. Useful for scripting batch
operations, automating pipelines, and extending CVC at runtime.

It runs them on a synchronous scheduler of its own, with the
`round_robin` policy (`state_exec.policy` is not read), on one thread, so
`(await)` returns at once instead of waiting a frame. `cvc serve
--enable-exec` does the same for submitted programs. Which scheduler each
host uses is in
[STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md#which-scheduler-runs-a-program).

### Inline Expressions

```bash
# Arithmetic
cvc exec -e '(+ 1 2 3)'          # → 6
cvc exec -e '(* 7 6)'            # → 42
cvc exec -e '(/ 355 113.0)'      # → 3.1415929203539825

# Variables and functions
cvc exec -e '(let ((x 10) (y 20)) (+ x y))'   # → 30
cvc exec -e '(let ((sq (lambda (x) (* x x)))) (sq 9))'  # → 81

# Conditionals
cvc exec -e '(if (> 5 3) 99 0)'  # → 99

# Lists
cvc exec -e '(car (list 10 20 30))'   # → 10
cvc exec -e '(cdr (list 10 20 30))'   # → (20 30)
cvc exec -e '(length (list 1 2 3 4))' # → 4
```

### Script Files

```bash
# Write a script
cat > pipeline.sx << 'EOF'
(let ((pi 3.14159)
      (r  5))
  (* pi r r))
EOF

# Execute it
cvc exec -f pipeline.sx          # → 78.53975
```

A `.clew` file is read as clew, the DSL written with lines and indented blocks
([CLEW.md](CLEW.md)). `--dialect sexp|clew` says how any script is written, `-e` included.
`--print sexp|clew` writes a script in either spelling, with its comments, instead of running
it ([CLEW.md](CLEW.md#converting-a-file)).

```bash
cat > pipeline.clew << 'EOF'
let ((pi 3.14159) (r 5))
  * pi r r
EOF
cvc exec -f pipeline.clew                    # → 78.53975
cvc exec --dialect clew -e '+ 1 2 3'         # → 6
cvc exec --print sexp -f pipeline.clew       # (let ((pi 3.14159) (r 5)) (* pi r r))
```

### Script Arguments

Every word after `-f FILE` (or `-e EXPR`) is the script's, as with `python script.py ...`:
`cvc exec`'s own options go before `-f` or `-e`. The script gets the words, read-only, at
`argv`: `@argv` is them joined by spaces, and `(state-data-get "argv")` is the list.

```bash
cvc exec -e '@argv' one two                    # → "one two"
cvc exec --max-steps 1000 -f tool.sx a b       # the limit is cvc exec's; a and b the script's
```

A script that wants typed arguments declares them with `parse-args`: the entries of a
document's `args:` block ([ARIADNE.md](ARIADNE.md) §5.6), each written as a list `(name [type]
key value ...)`. `type` is `string` (the default), `bool`, `int` or `float`; the keys are
`default`, `help`, `required` and `positional`. A leading string is the description. It gives a
dict of the values, typed, and publishes each at `args.<name>` too.

```bash
cat > greet.clew << 'END'
; greet.clew: say hello to someone, a few times
args <- parse-args "Say hello to someone."
  '(name string positional #t required #t help "who to greet")
  '(times int default 1 help "how many times")
for i (range args["times"])
  print (str-concat "hello, " args["name"])
END

cvc exec -f greet.clew Ada --times 2           # "hello, Ada" (twice: print quotes a string)
cvc exec -f greet.clew --help                  # the usage on stdout; exit 0
cvc exec -f greet.clew Ada --times many        # what is wrong, and the usage, on stderr; exit 2
```

`--help` or `-h` ends the run where `parse-args` is called: `cvc exec` prints the usage (the
description, then a line for each argument) and exits 0. Words the entries don't accept end it
there too: `cvc exec` says what is wrong (`cvc exec: greet.clew: --times: 'many' is not an
int`), prints the usage on stderr, and exits 2, as `ari` does for a document's `args:`. When a
script's word is one of `cvc exec`'s own options (`--max-steps`), a note says to put it before
`-f`. Ending the run ends every process the script started. An entry `parse-args` can't take is
an error in the script (a `ValueError` or a `TypeError`, exit 1).

### Standard Input and Output

A script's stdin, stdout and stderr are `cvc exec`'s own, so a script can be a stage of a
pipeline. `(read-line)` gives the next line without its line end, and nil at the input's end;
`print` writes a line to stdout (a string in quotes) and `eprint` one to stderr; `(msg-send
"stdout" text)` writes the text exactly as it is, with no line end added.

```bash
cat > got.sx << 'EOF'
(begin
  (set l (read-line))
  (while l (begin (msg-send "stdout" (str-concat "got " l "\n")) (set l (read-line))))
  l)
EOF
printf 'one\ntwo\n' | cvc exec -f got.sx       # got one, then got two
```

`(msg-recv "stdin")` gives a line with its line end, as the message's `payload`. With
`--stdin bytes` the input comes as bytes, in chunks of at most 64 KiB, instead of lines. stdin is
read only once the script asks for it. A `print` waits while stdout's reader is behind; once that
reader has gone it raises, and the exit status is 1. Toward a terminal, control characters are
written escaped (`\x1b`) unless `--stdio-raw`; pipes and files get every byte as it was written.

### State and Errors

A script has the state intrinsics an Ariadne program has: `@path` reads a node, `(<- @path v)`
writes one, and `state-ref`, `state-set` and the rest
([STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md)). The tree is this `cvc`
process's own, so what a script writes is gone when it ends. A process it spawns has them too,
in a scope of its own, so it can send messages, and the script can move it with `snapshot` and
`restore` (the guide's section 9).

```bash
cvc exec -e '(<- @t.x 5) (+ @t.x 1)'        # → 6
```

An error the script doesn't catch ends it: the error goes to stderr as `cvc exec: Class: message`
and the exit status is 1. So does a limit that kills it (below).

```bash
cvc exec -e '(no-such-function 1)'          # cvc exec: NameError: unknown function ... ; exit 1
```

### Resource Limits

`cvc exec`'s options go before `-f` or `-e`: after it they are the script's arguments (above).

```bash
# Limit execution steps (prevent runaway scripts)
cvc exec --max-steps 1000 -e '(+ 1 2)'

# Limit execution time (in seconds)
cvc exec --max-time 5.0 -e '(+ 1 2)'

# Name the process (for ps output)
cvc exec --name my-computation -e '(+ 1 2)'
```

### Coverage

```bash
# Count which forms, decision arms and functions a script ran: one shard per run
cvc exec --coverage cov/ -f pipeline.sx
CVC_ARI_COVERAGE=cov/ cvc exec -f pipeline.sx    # the same, from the environment

# Add the shards up over a code base, scripts never run included at 0 % (.sx and .clew)
echo 'gate scripts scripts/**/*.sx' > code_base.txt
cvc coverage report --code-base code_base.txt --shards cov/ --lcov cov.info --summary cov.md
```

The shards are the `ari-coverage/1` files Ariadne's hosts write, and `cvc coverage report` is
`ari coverage report`; [ARIADNE.md](ARIADNE.md) ("Document coverage") has the format and the
report's rules.

### Process Listing

```bash
# List running state_exec processes
cvc ps
```

---

## Distributed State Server

The `serve` command runs a headless CVC state server that volrover3
instances — or other CVC clients — can connect to for shared state
replication. The server uses the `distributed_state_session` API which
supports multiple transport backends, clustering, authentication,
subtree delegation, and optional script execution.

### Standalone Server

```bash
# Start a server on a Unix socket (same-host usage)
cvc serve -l /tmp/cvc_state.sock -t ipc

# Start a server on a TCP port (networked, requires CVC_ENABLE_GRPC)
cvc serve -l 0.0.0.0:50051 -t grpc

# With a custom cluster and node identity
cvc serve -l 0.0.0.0:50051 -t grpc \
    --cluster-id my-lab \
    --node-id workstation-1

# Enable the script execution engine
cvc serve -l 0.0.0.0:50051 -t grpc --enable-exec

# Use persistent blob storage (for large volumes/geometries)
cvc serve -l 0.0.0.0:50051 -t grpc \
    --blob-store-path /var/lib/cvc/blobs
```

### Forming a Cluster

Connect multiple servers into a peer cluster. Each node connects to
one or more seed peers; state mutations replicate automatically.

```bash
# Node 1 (first node — no seeds needed)
cvc serve -l 0.0.0.0:50051 -t grpc \
    --cluster-id research-lab \
    --node-id node-1

# Node 2 (joins node-1)
cvc serve -l 0.0.0.0:50052 -t grpc \
    --cluster-id research-lab \
    --node-id node-2 \
    --seed 192.168.1.10:50051

# Node 3 (joins both for redundancy)
cvc serve -l 0.0.0.0:50053 -t grpc \
    --cluster-id research-lab \
    --node-id node-3 \
    --seed 192.168.1.10:50051 192.168.1.11:50052

# Enable conflict resolution (last-writer-wins)
cvc serve -l 0.0.0.0:50051 -t grpc \
    --cluster-id research-lab \
    --node-id node-1 \
    --resolve-conflicts
```

**Sync modes** control how each node participates:

| Mode | Flag | Description |
|------|------|-------------|
| `read-write` | `--sync-mode read-write` | Bidirectional replication (default) |
| `read-only` | `--sync-mode read-only` | Mirror remote writes, reject local |
| `authoritative` | `--sync-mode authoritative` | This node owns writes |

### Subtree Delegation

Delegate ownership of a state subtree to a different cluster — useful
for multi-team setups where different groups own different parts of
the state tree.

```bash
# Delegate the "simulation" subtree to a compute cluster
cvc serve -l 0.0.0.0:50051 -t grpc \
    --cluster-id viz-cluster \
    --node-id viz-1 \
    --delegate simulation:compute-cluster:compute-1.internal:50051

# Delegate with a lease duration (3600 seconds = 1 hour)
cvc serve -l 0.0.0.0:50051 -t grpc \
    --cluster-id viz-cluster \
    --node-id viz-1 \
    --delegate rendering.gpus:gpu-cluster:gpu-node-1:50051:3600

# Multiple delegations
cvc serve -l 0.0.0.0:50051 -t grpc \
    --cluster-id main \
    --node-id coordinator \
    --delegate sim:sim-cluster:sim-1:50051 \
    --delegate viz:viz-cluster:viz-1:50052
```

**Delegation format:** `path:cluster_id:endpoint[:lease_seconds]`

### Authentication and TLS

For production deployments, enable TLS encryption and bearer token
authentication:

```bash
# TLS only (encrypted, no client auth)
cvc serve -l 0.0.0.0:50051 -t grpc \
    --tls-cert /etc/cvc/server.pem \
    --tls-key /etc/cvc/server-key.pem \
    --tls-ca /etc/cvc/ca.pem

# Mutual TLS (both sides authenticate)
cvc serve -l 0.0.0.0:50051 -t grpc \
    --tls-cert /etc/cvc/server.pem \
    --tls-key /etc/cvc/server-key.pem \
    --tls-ca /etc/cvc/ca.pem \
    --tls-require-client-auth

# Bearer token authentication
cvc serve -l 0.0.0.0:50051 -t grpc \
    --auth-token my-secret-token

# TLS + auth (recommended for production)
cvc serve -l 0.0.0.0:50051 -t grpc \
    --tls-cert /etc/cvc/server.pem \
    --tls-key /etc/cvc/server-key.pem \
    --tls-ca /etc/cvc/ca.pem \
    --auth-token my-secret-token

# Enforcement policies
cvc serve -l 0.0.0.0:50051 -t grpc \
    --enforce-authority \
    --enforce-write-policy \
    --resolve-conflicts
```

### Cluster Health Monitoring

Connect to a running cluster and print a diagnostic report:

```bash
# Check cluster health
cvc cluster-status \
    -l /tmp/status_probe.sock -t ipc \
    --seed /tmp/cvc_state.sock

# Over gRPC
cvc cluster-status \
    -l 0.0.0.0:50099 -t grpc \
    --seed 192.168.1.10:50051 \
    --cluster-id research-lab

# With authentication
cvc cluster-status \
    -l 0.0.0.0:50099 -t grpc \
    --seed 192.168.1.10:50051 \
    --auth-token my-secret-token
```

The report includes peer status, delegation table, blob store
statistics, shard replication metrics, and conflict counts.

---

## Input Traces

`cvc trace` reads an input trace (`cvc.input_trace/v1`, [INPUT_TRACE.md](INPUT_TRACE.md)): a
session's inputs stamped by world-clock tick, with its starting state and its state hashes.

```bash
cvc trace info session.trace
```

prints the world, the step, the span, the agents and their policies, and the inputs by key and
by verb.

```bash
cvc trace verify session.trace
```

replays the trace headlessly (a kinematic `cvc.nav.sim_world/v1` world) and compares every
state hash it holds. It exits 1 when the replay departs, naming the first tick that differs.
`--policy INDEX=FILE` replays it on another build of a policy, and `--threads N` sets the
threads a step runs on.

---

## World Identity

`cvc terrain` works with a generated world's identity ([roadmap/WORLD_IDENTITY.md](roadmap/WORLD_IDENTITY.md)): a
spec (`cvc.world_spec/1`: the generator and its output version, every parameter, the seed, and the files it reads by
SHA-256), its id (the SHA-256 of the spec's canonical bytes) and the digest of the world it makes.

```bash
cvc terrain hash world.json                      # the id
cvc terrain hash --params params.json --input building_library=buildings.glb
cvc terrain resolve ad2ab8577294 --registry worlds.jsonl
cvc terrain verify world.json                    # make it; print the digest and each layer's
cvc terrain verify ad2ab8577294 --registry worlds.jsonl --digest <64 hex>
```

`hash --canonical` also prints the canonical bytes. `resolve` takes an id or a prefix of at least 8 characters from
the `--registry` files (one spec a line). `verify` exits 1 when `--digest` is given and the world's differs; an input
whose bytes are not the spec's, or that is not on this host, is an error, never a different world.

### Families, splits and sealed sets

A **family** (`cvc.world_family/1`) names many worlds: a generator and its version, a `base` (every parameter not
ranged), `ranges` per parameter, a seed range and inputs. A range is `{"step": [lo, hi, s]}` (decimals of at most six
fractional digits; `hi - lo` a whole number of steps), `{"int": [lo, hi]}` or `{"choice": [...]}` (values as a spec
writes them, enums by name). Member `i` is a world spec with seed `i` and each ranged parameter drawn from a hashed
integer generator keyed on (the family's id, `i`, the parameter's name), so a family and an index give the same world
id on every platform; `inc/cvc/world/world_family.h` documents the canonical bytes and the draw.

```json
{"format": "cvc.world_family/1",
 "generator": {"name": "generated_world", "version": 1},
 "base": {"half_m": 300, "trees": 120},
 "ranges": {"amp_m": {"step": [10, 60, 2.5]}, "buildings": {"int": [30, 300]},
            "preset": {"choice": ["standard", "urban"]}},
 "seeds": [1, 99999]}
```

A **split** (`cvc.world_split/1`) names which worlds play which role: index ranges of the family's members, full
world ids, or a sealed manifest by its SHA-256. Roles never share a world.

```json
{"format": "cvc.world_split/1", "family": "<family id>",
 "roles": {"train": [[1, 89999]], "validation": [[90000, 94999]], "test": "sealed:<sha256>"}}
```

A **manifest** (`cvc.world_manifest/1`) is what a sealed role holds: `{"worlds": [{"id": ..., "spec": ...,
"payload": ...}, ...]}`, each world's spec optional (it must hash to the id) and its payload any JSON, kept as given.

```bash
cvc terrain family family.json --id                # the family's id (--canonical: its bytes too)
cvc terrain family family.json --range 1..20       # "<index> <world id>" a line
cvc terrain family family.json --range 1..20 --specs > worlds.jsonl   # a registry file
cvc terrain family cvc:town --range 10000..10031   # one of libcvc's own families, by name
cvc terrain families                               # libcvc's families: name, id, seeds, ranges, base
cvc terrain families --json                        # the same, one JSON object a line
cvc terrain families town > town.family.json       # a family's file, as shipped
cvc terrain split split.json                       # the split's id and each role's size
cvc terrain split split.json --family family.json --role train        # the role's world ids
cvc terrain seal test.json --store /campaigns/sealed                  # prints the digest
cvc terrain open <digest> --store /campaigns/sealed --campaign spring-run
```

**libcvc's own families** are compiled in and named `cvc:<name>` wherever a family file is taken (`family`, `split
--family`, and a split's `"family"`, which may be written `"cvc:town"` and is read as its id;
[roadmap/WORLD_IDENTITY.md §7](roadmap/WORLD_IDENTITY.md#7-families-splits-and-sealed-sets-wi4)). A split whose family
is one of them needs no `--family`. libcvc ships no splits; a new one takes the convention train 1–99,999,
validation 100,000–199,999, test from 200,000 up.

`split --family` also checks the split against its family (the ids match, every range is inside the seeds, no listed
world id is a member some range holds). `seal` writes the manifest's bytes, as given, into the store and prints their
SHA-256; `open` prints them and appends a line (time, campaign, digest, user, host, outcome) to the store's
`open.log`. A campaign's second open of a manifest is refused (and logged as `refused`) unless `--again` is given
(logged as `again`). Keep the store outside any repository that trains on it; libcvc gives the tool, not the store.

---

## Run Collections

`cvc nav runs` reads many training runs and scored episodes as one table, keyed by the world each ran on
([NAV_LAB.md, "Run collections"](NAV_LAB.md#run-collections); design in
[roadmap/NAV_RUN_COLLECTIONS.md](roadmap/NAV_RUN_COLLECTIONS.md)). RUNS are `cvc.nav.runs/1` indexes, directories (their
`index.jsonl`, or indexed on the fly), run logs or training histories.

```bash
cvc nav runs index runs/b2 --out runs/b2/index.jsonl     # from the run logs and histories under it
cvc nav runs ls runs/b2 --where "world.role == 'test' && world.amp_m >= 25"
cvc nav runs ls runs/b2 --columns world.short,world.buildings,policy,metrics.reach --limit 0
cvc nav runs agg runs/b2 --metric metrics.reach --group policy --bin world.amp_m --each
cvc nav runs contrast runs/b2 --metric metrics.reach --a const --b state \
    --bin world.buildings --quantiles 4 --trend world.buildings --json contrast.json
```

`agg` prints each group's and bin's mean with a two-level bootstrap interval (worlds, then episodes within each;
`--cluster` names another column, `--resamples`, `--seed`, `--level`). `contrast` pairs B with A on the index's keys
(world, seed, pair by default), and prints per bin B − A, its interval, its p-value Holm-adjusted across the bins and a
Bonferroni-wide interval for all bins together; `--trend COLUMN` adds the slope of B − A against a world parameter.
Bins: `--each` (each value), `--edges e0,e1,...` or `--quantiles N` (of the per-world values).

---

## Build Options

The commands available in `cvc` depend on build-time flags:

| Feature | CMake Flag | Default | Commands Affected |
|---------|-----------|---------|-------------------|
| SDF computation | `CVC_ENABLE_SDF` | ON | `sdf`, `bunny --volume` |
| Meshing (LBIE) | `CVC_ENABLE_MESHER` | ON | `iso`, `tetrahedralize`, `hexahedralize`, `tetrahedralize2`, `layer-mesh` |
| gRPC transport | `CVC_ENABLE_GRPC` | OFF | `serve -t grpc`, `cluster-status -t grpc` |
| Legacy XMLRPC | `CVC_USING_XMLRPC` | OFF | `server`, `client` (legacy) |

The `serve` command always supports IPC transport (`-t ipc`). To enable
gRPC for networked clustering, build with:

```bash
cmake .. -DCVC_ENABLE_GRPC=ON
```

The `exec`, `state`, and `ps` commands are always available.
