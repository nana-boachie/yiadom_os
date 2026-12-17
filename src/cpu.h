#ifndef YIADOM_CPU_H
#define YIADOM_CPU_H

#include <stdint.h>

struct cpu_info {
    char vendor[13];
    char brand[49];
    uint32_t family, model, stepping;
    uint32_t features_edx, features_ecx;
    int has_cpuid;
};

void cpu_identify(struct cpu_info *info);
/* Writes the names of supported features, separated by spaces. */
void cpu_feature_list(const struct cpu_info *info, char *out, uint32_t size);

#endif
