#ifndef GLIBC_COMPAT_H
#define GLIBC_COMPAT_H
/* R451m/R451p (2026-12-07): C23 redirect immunity.
 * Iron-proof: Debian gcc14 + glibc 2.41 header redirects atoi/atol/strtol to
 * __isoc23_strtol@GLIBC_2.38 under _GNU_SOURCE; neither -std=gnu11 nor a
 * post-header asm binding overrides __REDIRECT (both paths tested and failed).
 * Root fix: local implementation + macro replacement -- call sites leave the
 * C23 symbol surface entirely (env-var parsing simple decimal, semantics
 * equivalent to atoi/atol: skip ws, optional sign, decimal truncation). */
static long cgm_atol(const char *s)
{
    long v = 0;
    int neg = 0;
    if (s == (void *)0) return 0;
    while (*s == ' ' || (*s >= 9 && *s <= 13)) s++;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') { s++; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return neg ? -v : v;
}
static int cgm_atoi(const char *s) { return (int)cgm_atol(s); }
#define atoi cgm_atoi
#define atol cgm_atol
#endif
