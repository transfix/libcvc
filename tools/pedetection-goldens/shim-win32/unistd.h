// Windows only: the POSIX <unistd.h> calls legacy PEDetection makes (open, read, write, lseek,
// close on raw file descriptors), from the CRT's <io.h>, and the permission bits it passes to
// chmod. The driver sets the CRT's default file mode to binary, so these descriptors read the
// voxels as POSIX does. Part of tools/pedetection-goldens: never built into libcvc.
#pragma once
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#ifndef S_IRUSR
#define S_IRUSR _S_IREAD
#define S_IWUSR _S_IWRITE
#define S_IRGRP 0
#define S_IROTH 0
#endif
