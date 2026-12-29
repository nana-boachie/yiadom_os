#include "cpu.h"
#include "kstring.h"

static void cpuid(uint32_t leaf, uint32_t r[4])
{
    __asm__ volatile("cpuid"
                     : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3])
                     : "a"(leaf), "c"(0));
}

/* CPUID exists if software can flip the ID bit (21) in EFLAGS. */
static int cpuid_supported(void)
{
    uint32_t before, after;
    __asm__ volatile(
        "pushf\n\t"
        "pop %0\n\t"
        "mov %0, %1\n\t"
        "xor $0x200000, %1\n\t"
        "push %1\n\t"
        "popf\n\t"
        "pushf\n\t"
        "pop %1\n\t"
        "push %0\n\t"
        "popf"
        : "=&r"(before), "=&r"(after));
    return ((before ^ after) & 0x200000) != 0;
}

void cpu_identify(struct cpu_info *info)
{
    memset(info, 0, sizeof *info);
    info->has_cpuid = cpuid_supported();
    if (!info->has_cpuid) {
        strlcopy(info->vendor, "unknown", sizeof info->vendor);
        return;
    }

    uint32_t r[4];
    cpuid(0, r);
    uint32_t max_leaf = r[0];
    memcpy(info->vendor, &r[1], 4); /* the vendor string is in ebx, edx, ecx */
    memcpy(info->vendor + 4, &r[3], 4);
    memcpy(info->vendor + 8, &r[2], 4);

    if (max_leaf >= 1) {
        cpuid(1, r);
        info->stepping = r[0] & 0xF;
        info->model = (r[0] >> 4) & 0xF;
        info->family = (r[0] >> 8) & 0xF;
        if (info->family == 0xF)
            info->family += (r[0] >> 20) & 0xFF;
        if (info->family == 0x6 || info->family >= 0xF)
            info->model += ((r[0] >> 16) & 0xF) << 4;
        info->features_ecx = r[2];
        info->features_edx = r[3];
    }

    cpuid(0x80000000u, r);
    if (r[0] >= 0x80000004u) {
        for (uint32_t i = 0; i < 3; ++i) {
            cpuid(0x80000002u + i, r);
            memcpy(info->brand + i * 16, r, 16);
        }
        const char *start = info->brand;
        while (*start == ' ')
            ++start;
        memmove(info->brand, start, strlen(start) + 1);
    }
}

void cpu_feature_list(const struct cpu_info *info, char *out, uint32_t size)
{
    static const struct { int ecx; uint32_t bit; const char *name; } features[] = {
        {0, 0, "fpu"}, {0, 4, "tsc"}, {0, 5, "msr"}, {0, 6, "pae"}, {0, 8, "cx8"},
        {0, 9, "apic"}, {0, 13, "pge"}, {0, 15, "cmov"}, {0, 23, "mmx"},
        {0, 24, "fxsr"}, {0, 25, "sse"}, {0, 26, "sse2"}, {0, 28, "htt"},
        {1, 0, "sse3"}, {1, 9, "ssse3"}, {1, 19, "sse4.1"}, {1, 20, "sse4.2"},
        {1, 23, "popcnt"}, {1, 25, "aes"}, {1, 28, "avx"}, {1, 30, "rdrand"},
        {1, 31, "hypervisor"},
    };
    uint32_t at = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < sizeof features / sizeof features[0]; ++i) {
        uint32_t reg = features[i].ecx ? info->features_ecx : info->features_edx;
        if (!(reg & (1u << features[i].bit)))
            continue;
        uint32_t length = (uint32_t)strlen(features[i].name);
        if (at + length + 2 > size)
            break;
        if (at)
            out[at++] = ' ';
        memcpy(out + at, features[i].name, length);
        at += length;
        out[at] = 0;
    }
}
