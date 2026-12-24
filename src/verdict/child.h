/* child.h -- a whole program's main, run in a forked child. */
#ifndef DRYDOCK_VERDICT_CHILD_H
#define DRYDOCK_VERDICT_CHILD_H

/* Runs fn(argc, argv) in a forked child with stdout and stderr to out_path, a new file. The wait status, or -1 when
 * out_path cannot be made or fork fails. */
int vd_child_run(int (*fn)(int, char **), int argc, char **argv, const char *out_path);

#endif
