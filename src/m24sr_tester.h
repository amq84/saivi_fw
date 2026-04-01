#ifndef M24SR_TESTER_H
#define M24SR_TESTER_H

#include "m24sr.h"

int m24sr_tester_run(const struct m24sr_config *cfg);
void m24sr_tester_print_config(const struct m24sr_config *cfg);

#endif
