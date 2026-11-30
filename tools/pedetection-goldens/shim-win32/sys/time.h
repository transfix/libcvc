// Windows only: legacy PEDetection includes <sys/time.h> and uses nothing from it (its Timer uses
// time()). The CRT has no such header. Part of tools/pedetection-goldens: never built into libcvc.
#pragma once
#include "../unistd.h"

#include <time.h>
