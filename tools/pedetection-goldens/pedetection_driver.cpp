// pedetection_legacy: runs legacy PEDetection (Sangmin Park, 2006) on one rawiv file, through its
// own entry, PEDetection(const char*) in main.cpp, as VolumeRover would have called it. That entry
// reads the file's dimensions and value range, maps the values to 0..255, and runs Classification
// (Control.cpp): diffusion, gradients, GVF seed points, initial values, second derivatives, EM,
// then VesselSeg's lungs, heart, arteries and PE detection. Every result is written beside the
// input, named after it.
//
// On Windows a crash prints its exception and stack (with the PDB of a RelWithDebInfo build) before
// the process ends, so a run's log says where the legacy code failed.
//
// Part of tools/pedetection-goldens (README.md): never built into libcvc. Research code; not for
// clinical use.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <fcntl.h>
#include <stdlib.h>
#include <windows.h>
// windows.h first
#include <dbghelp.h>
#endif

void PEDetection(const char *filename);

// The opt-in hook in the build tree's copy of Control.cpp (CMakeLists.txt). With
// PEDETECTION_RANGES="lungs_min lungs_max soft_min soft_max muscle_min muscle_max vessel_min
// vessel_max" (eight values on the 0..255 scale), VesselExtraction gets these ranges instead of the
// EM clusters at fixed indices. Unset, it returns 0 and the code computes what it did.
int pedetection_override_ranges(int *out) {
  const char *s = std::getenv("PEDETECTION_RANGES");
  if (!s || !*s)
    return 0;
  if (std::sscanf(s, "%d %d %d %d %d %d %d %d", &out[0], &out[1], &out[2], &out[3], &out[4],
                  &out[5], &out[6], &out[7]) != 8) {
    std::fprintf(stderr, "pedetection_legacy: PEDETECTION_RANGES needs eight values: %s\n", s);
    std::exit(2);
  }
  std::printf("pedetection_legacy: material ranges from PEDETECTION_RANGES, not the EM clusters\n");
  return 1;
}

#ifdef _WIN32
static LONG WINAPI report_crash(EXCEPTION_POINTERS *info) {
  std::fflush(stdout);
  std::fprintf(stderr, "pedetection_legacy: exception 0x%08lx at %p\n",
               info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress);
  HANDLE process = GetCurrentProcess();
  SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
  SymInitialize(process, nullptr, TRUE);
  CONTEXT ctx = *info->ContextRecord;
  STACKFRAME64 frame = {};
  frame.AddrPC.Offset = ctx.Rip;
  frame.AddrFrame.Offset = ctx.Rbp;
  frame.AddrStack.Offset = ctx.Rsp;
  frame.AddrPC.Mode = frame.AddrFrame.Mode = frame.AddrStack.Mode = AddrModeFlat;
  for (int depth = 0; depth < 40; ++depth) {
    if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &ctx, nullptr,
                     SymFunctionTableAccess64, SymGetModuleBase64, nullptr) ||
        frame.AddrPC.Offset == 0)
      break;
    char buf[sizeof(SYMBOL_INFO) + 512] = {};
    SYMBOL_INFO *sym = reinterpret_cast<SYMBOL_INFO *>(buf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 511;
    DWORD64 disp = 0;
    IMAGEHLP_LINE64 line = {};
    line.SizeOfStruct = sizeof line;
    DWORD ldisp = 0;
    const bool have_sym = SymFromAddr(process, frame.AddrPC.Offset, &disp, sym);
    const bool have_line = SymGetLineFromAddr64(process, frame.AddrPC.Offset, &ldisp, &line);
    std::fprintf(stderr, "  #%d %s", depth, have_sym ? sym->Name : "?");
    if (have_line)
      std::fprintf(stderr, " (%s:%lu)", line.FileName, line.LineNumber);
    std::fprintf(stderr, "\n");
  }
  std::fflush(stderr);
  return EXCEPTION_EXECUTE_HANDLER;
}
#endif

int main(int argc, char **argv) {
  if (argc != 2 || std::strlen(argv[1]) < 7 ||
      std::strcmp(argv[1] + std::strlen(argv[1]) - 6, ".rawiv") != 0) {
    std::fprintf(stderr, "usage: pedetection_legacy <scan>.rawiv\n");
    return 2;
  }
  // Unbuffered, so a crash loses none of the legacy code's progress lines (it mixes printf and
  // cout).
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  // The legacy code reads and writes voxels with POSIX open/read/write and no O_BINARY; on
  // Windows the CRT's default text mode would translate them.
  _set_fmode(_O_BINARY);
  SetUnhandledExceptionFilter(report_crash);
#endif
  PEDetection(argv[1]);
  std::printf("pedetection_legacy: PEDetection returned\n");
  return 0;
}
