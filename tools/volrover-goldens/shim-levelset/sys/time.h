// What the level-set libraries time themselves with; the numbers are not used.
#ifndef VOLROVER_GOLDENS_SYS_TIME_H
#define VOLROVER_GOLDENS_SYS_TIME_H
struct levelset_timeval {
  long tv_sec, tv_usec;
};
#define timeval levelset_timeval
inline int gettimeofday(levelset_timeval *t, void *) {
  t->tv_sec = t->tv_usec = 0;
  return 0;
}
#endif
