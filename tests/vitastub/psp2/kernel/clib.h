/*
 * Host substitute for psp2/kernel/clib.h. See the comment in
 * tests/vitastub/psp2/io/fcntl.h: for the parser tests only.
 *
 * The signatures were copied from
 * $VITASDK/arm-vita-eabi/include/psp2/kernel/clib.h so a type change breaks the
 * test's build just as it breaks the module's.
 */
#ifndef RA_TEST_PSP2_KERNEL_CLIB_H
#define RA_TEST_PSP2_KERNEL_CLIB_H

/* SceSize, no size_t: en la Vita es de 32 bits y en el host size_t es de 64.
 * The same type is used so the test compiles with the same conversions as the
 * real module. */
typedef unsigned int SceSize;

void   *sceClibMemset(void *dst, int ch, SceSize len);
void   *sceClibMemcpy(void *dst, const void *src, SceSize len);
SceSize sceClibStrnlen(const char *s1, SceSize max_len);
char   *sceClibStrncpy(char *dst, const char *src, SceSize len);
int     sceClibStrncmp(const char *s1, const char *s2, SceSize len);
int     sceClibStrncasecmp(const char *s1, const char *s2, SceSize len);

#endif
