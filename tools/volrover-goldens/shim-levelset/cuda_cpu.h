// A stand-in for the part of CUDA 2.x and its cutil that volrover's level-set libraries use
// (src/MSLevelSet, src/HigherOrderSegmentation, src/MultiphaseSegmentation), so that they build
// with a C++ compiler and run on the CPU: levelset_driver.cpp, for cvc::level_set_segmentation's
// A/B. Written for that, from CUDA's documented behaviour; none of NVIDIA's code is here.
//
// "Device" memory is the heap's, zero-filled, and a kernel's threads run one after another: each
// kernel of these libraries writes only its own voxel of a buffer no kernel reads meanwhile, so the
// order does not matter. A 3-D copy takes its extent in elements when an array takes part and in
// bytes otherwise, and a texture read outside the array reads its nearest voxel (unnormalized
// coordinates clamp, whatever the address mode says).
#ifndef VOLROVER_GOLDENS_CUDA_CPU_H
#define VOLROVER_GOLDENS_CUDA_CPU_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#define __global__ static
#define __device__ static
#define __constant__ // written after __device__

struct float2 {
  float x, y;
};
struct float3 {
  float x, y, z;
};
struct float4 {
  float x, y, z, w;
};
struct int3 {
  int x, y, z;
};
struct uint3 {
  unsigned x, y, z;
};
inline float2 make_float2(float x, float y) { return {x, y}; }
inline float3 make_float3(float x, float y, float z) { return {x, y, z}; }
inline float4 make_float4(float x, float y, float z, float w) { return {x, y, z, w}; }
inline int3 make_int3(int x, int y, int z) { return {x, y, z}; }
struct dim3 {
  unsigned x, y, z;
  dim3(unsigned a = 1, unsigned b = 1, unsigned c = 1) : x(a), y(b), z(c) {}
};

static uint3 blockIdx, threadIdx;
static dim3 blockDim;
// name<<<grid, block>>>(args), which the copies of the sources spell cuda_launch(grid, block,
// name)(args).
template <class F> struct cuda_launcher {
  dim3 grid, block;
  F kernel;
  template <class... A> void operator()(A... a) const {
    blockDim = block;
    for (blockIdx.z = 0; blockIdx.z < grid.z; ++blockIdx.z)
      for (blockIdx.y = 0; blockIdx.y < grid.y; ++blockIdx.y)
        for (blockIdx.x = 0; blockIdx.x < grid.x; ++blockIdx.x)
          for (threadIdx.z = 0; threadIdx.z < block.z; ++threadIdx.z)
            for (threadIdx.y = 0; threadIdx.y < block.y; ++threadIdx.y)
              for (threadIdx.x = 0; threadIdx.x < block.x; ++threadIdx.x)
                kernel(a...);
  }
};
template <class F> cuda_launcher<F> cuda_launch(dim3 grid, dim3 block, F kernel) {
  return {grid, block, kernel};
}
inline unsigned __umul24(unsigned a, unsigned b) { return (a & 0xffffffu) * (b & 0xffffffu); }

enum cudaError_t { cudaSuccess = 0, cudaErrorUnknown = 30 };
inline cudaError_t cudaGetLastError() { return cudaSuccess; }
inline const char *cudaGetErrorString(cudaError_t) { return "no error"; }
inline cudaError_t cudaThreadSynchronize() { return cudaSuccess; }
inline cudaError_t cudaSetDevice(int) { return cudaSuccess; }

struct cudaExtent {
  size_t width, height, depth;
};
struct cudaPos {
  size_t x, y, z;
};
struct cudaPitchedPtr {
  void *ptr;
  size_t pitch, xsize, ysize;
};
inline cudaExtent make_cudaExtent(size_t w, size_t h, size_t d) { return {w, h, d}; }
inline cudaPos make_cudaPos(size_t x, size_t y, size_t z) { return {x, y, z}; }
inline cudaPitchedPtr make_cudaPitchedPtr(void *p, size_t pitch, size_t xs, size_t ys) {
  return {p, pitch, xs, ys};
}
struct cudaChannelFormatDesc {
  int bytes;
};
template <class T> cudaChannelFormatDesc cudaCreateChannelDesc() { return {int(sizeof(T))}; }
struct cudaArray {
  cudaExtent size;
  size_t bytes;
  char *data;
};
enum cudaMemcpyKind { cudaMemcpyHostToDevice, cudaMemcpyDeviceToHost, cudaMemcpyDeviceToDevice };

inline cudaError_t cudaMalloc(void **p, size_t n) {
  *p = std::calloc(n ? n : 1, 1);
  return *p ? cudaSuccess : cudaErrorUnknown;
}
inline cudaError_t cudaFree(void *p) {
  std::free(p);
  return cudaSuccess;
}
inline cudaError_t cudaMalloc3D(cudaPitchedPtr *p, cudaExtent e) { // e.width in bytes
  *p = {std::calloc(e.width * e.height * e.depth, 1), e.width, e.width, e.height};
  return p->ptr ? cudaSuccess : cudaErrorUnknown;
}
inline cudaError_t cudaMalloc3DArray(cudaArray **a, const cudaChannelFormatDesc *c, cudaExtent e) {
  *a = new cudaArray{e, size_t(c->bytes),
                     static_cast<char *>(std::calloc(e.width * e.height * e.depth, c->bytes))};
  return (*a)->data ? cudaSuccess : cudaErrorUnknown;
}
inline cudaError_t cudaFreeArray(cudaArray *a) {
  if (a)
    std::free(a->data);
  delete a;
  return cudaSuccess;
}
inline cudaError_t cudaMemcpy(void *to, const void *from, size_t n, cudaMemcpyKind) {
  std::memcpy(to, from, n);
  return cudaSuccess;
}
template <class T>
cudaError_t cudaMemcpyToSymbol(T &to, const void *from, size_t n, size_t offset, cudaMemcpyKind) {
  std::memcpy(reinterpret_cast<char *>(&to) + offset, from, n);
  return cudaSuccess;
}
inline cudaError_t cudaMemset3D(cudaPitchedPtr p, int v, cudaExtent e) {
  for (size_t z = 0; z < e.depth; ++z)
    for (size_t y = 0; y < e.height; ++y)
      std::memset(static_cast<char *>(p.ptr) + (z * p.ysize + y) * p.pitch, v, e.width);
  return cudaSuccess;
}
struct cudaMemcpy3DParms {
  cudaArray *srcArray;
  cudaPos srcPos;
  cudaPitchedPtr srcPtr;
  cudaArray *dstArray;
  cudaPos dstPos;
  cudaPitchedPtr dstPtr;
  cudaExtent extent;
  cudaMemcpyKind kind;
};
inline cudaError_t cudaMemcpy3D(const cudaMemcpy3DParms *p) {
  const size_t element = p->srcArray ? p->srcArray->bytes : p->dstArray ? p->dstArray->bytes : 1;
  const auto row = [](cudaArray *a, const cudaPitchedPtr &m, const cudaPos &at, size_t y,
                      size_t z) {
    return a ? a->data + ((at.z + z) * a->size.height + at.y + y) * a->size.width * a->bytes +
                   at.x * a->bytes
             : static_cast<char *>(m.ptr) + ((at.z + z) * m.ysize + at.y + y) * m.pitch + at.x;
  };
  for (size_t z = 0; z < p->extent.depth; ++z)
    for (size_t y = 0; y < p->extent.height; ++y)
      std::memcpy(row(p->dstArray, p->dstPtr, p->dstPos, y, z),
                  row(p->srcArray, p->srcPtr, p->srcPos, y, z), p->extent.width * element);
  return cudaSuccess;
}

enum { cudaReadModeElementType };
enum { cudaFilterModePoint, cudaFilterModeLinear };
enum { cudaAddressModeWrap, cudaAddressModeClamp };
template <class T, int D, int M> struct texture {
  int normalized, filterMode, addressMode[3];
  const cudaArray *array;
  const T *linear;
};
template <class T, int D, int M>
cudaError_t cudaBindTextureToArray(texture<T, D, M> &t, const cudaArray *a, cudaChannelFormatDesc) {
  t.array = a;
  return cudaSuccess;
}
template <class T, int D, int M>
cudaError_t cudaBindTexture(size_t *, texture<T, D, M> &t, const void *p, cudaChannelFormatDesc,
                            size_t = 0) {
  t.linear = static_cast<const T *>(p);
  return cudaSuccess;
}
template <class T, int D, int M> cudaError_t cudaUnbindTexture(texture<T, D, M> &t) {
  t.array = nullptr;
  t.linear = nullptr;
  return cudaSuccess;
}
template <class T, int M> T tex3D(const texture<T, 3, M> &t, float x, float y, float z) {
  const auto at = [](float v, size_t n) {
    return size_t(std::min(std::max(std::floor(v), 0.0f), float(n - 1)));
  };
  const cudaExtent &e = t.array->size;
  return reinterpret_cast<const T *>(
      t.array->data)[at(x, e.width) + e.width * (at(y, e.height) + e.height * at(z, e.depth))];
}
template <class T, int M> T tex1Dfetch(const texture<T, 1, M> &t, int i) { return t.linear[i]; }

// The driver API's memory query: a card with room.
enum CUresult { CUDA_SUCCESS = 0 };
typedef int CUdevice;
typedef void *CUcontext;
inline CUresult cuInit(unsigned) { return CUDA_SUCCESS; }
inline CUresult cuDeviceGet(CUdevice *d, int) {
  *d = 0;
  return CUDA_SUCCESS;
}
inline CUresult cuCtxCreate(CUcontext *c, unsigned, CUdevice) {
  *c = nullptr;
  return CUDA_SUCCESS;
}
inline CUresult cuCtxDetach(CUcontext) { return CUDA_SUCCESS; }
inline CUresult cuMemGetInfo(size_t *free, size_t *total) {
  *free = *total = size_t(1) << 30;
  return CUDA_SUCCESS;
}

// cutil.
#define CUDA_SAFE_CALL(x) (void)(x)
#define CUDA_SAFE_CALL_NO_SYNC(x) (void)(x)
#define CUT_SAFE_CALL(x) (void)(x)
#define cutilSafeCall(x) (void)(x)
#define cutilCheckError(x) (void)(x)
#define CUT_CHECK_ERROR(x) (void)0
inline int cutGetMaxGflopsDeviceId() { return 0; }
inline int cutCreateTimer(unsigned *t) {
  *t = 0;
  return 0;
}
inline int cutDeleteTimer(unsigned) { return 0; }
inline int cutResetTimer(unsigned) { return 0; }
inline int cutStartTimer(unsigned) { return 0; }
inline int cutStopTimer(unsigned) { return 0; }
inline float cutGetAverageTimerValue(unsigned) { return 0.0f; }
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

// drand48, seeded by the driver (srand48's start from a seed), so a run repeats on every platform.
extern std::uint64_t levelset_rand;
inline double levelset_drand48() {
  levelset_rand = (levelset_rand * 0x5DEECE66Dull + 0xBu) & ((1ull << 48) - 1);
  return double(levelset_rand) / double(1ull << 48);
}
#define drand48 levelset_drand48

#endif // VOLROVER_GOLDENS_CUDA_CPU_H
