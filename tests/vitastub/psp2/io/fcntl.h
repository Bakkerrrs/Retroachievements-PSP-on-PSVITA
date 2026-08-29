/*
 * Host substitute for psp2/io/fcntl.h.
 *
 * It exists so route-a/vita/ra_notify/src/ra_api.c can be compiled with the
 * system compiler and the credentials parser tested without a console. It is NOT
 * used in the real build: the Vita module uses VitaSDK's headers. The flag
 * values do not have to match Sony's -- here only tests/auth_test.c's own stub
 * interprets them.
 */
#ifndef RA_TEST_PSP2_IO_FCNTL_H
#define RA_TEST_PSP2_IO_FCNTL_H

typedef int SceUID;

#define SCE_O_RDONLY 0x0001
#define SCE_O_WRONLY 0x0002
#define SCE_O_CREAT  0x0200
#define SCE_O_TRUNC  0x0400

#define SCE_SEEK_SET 0
#define SCE_SEEK_CUR 1
#define SCE_SEEK_END 2

SceUID sceIoOpen(const char *file, int flags, int mode);
int    sceIoRead(SceUID fd, void *buf, unsigned int nbyte);
int    sceIoWrite(SceUID fd, const void *buf, unsigned int nbyte);
int    sceIoClose(SceUID fd);
/* The JSON-to-set conversion reads the file TWICE: the first time to extract
 * the game's id and title, which go in the header before the definitions. De ahi el rebobinado. */
long   sceIoLseek(SceUID fd, long offset, int whence);
/* El intermedio de la descarga se borra al convertirlo. */
int    sceIoRemove(const char *file);
/* The set is written to `<set>.PART` and renamed at the end, so the PSP side --
 * which waits for it to appear -- never sees a half-written file. */
int    sceIoRename(const char *from, const char *to);

#endif
