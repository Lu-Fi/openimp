/* #2334 test stubs: the T23 / T30 back ends are never created in
 * codec_create_cleanup_test (width 0), only released.  Separate file: the
 * real prototypes differ per platform. */
void OpenIMP_T30_HelixDestroy(void *h);
void OpenIMP_T30_RadixDestroy(void *h);
void OpenIMP_T23_HelixBs_Unprepare(void);
void OpenIMP_T23_HelixExit(void);
void OpenIMP_HelixJpeg_Release(void);
int AL_DevicePool_Close(int fd);
void OpenIMP_T30_HelixDestroy(void *h) { (void)h; }
void OpenIMP_T30_RadixDestroy(void *h) { (void)h; }
void OpenIMP_T23_HelixBs_Unprepare(void) {}
void OpenIMP_T23_HelixExit(void) {}
void OpenIMP_HelixJpeg_Release(void) {}
int AL_DevicePool_Close(int fd) { (void)fd; return 0; }
/* T23 startup markers go to a persistent log on the camera */
void openimp_t23_persist_write(const char *marker, unsigned long size);
void openimp_t23_persist_write(const char *marker, unsigned long size) { (void)marker; (void)size; }
int openimp_t23_persist_enabled(void);
int openimp_t23_persist_enabled(void) { return 0; }
int OpenIMP_T23_HelixBs_Prepare(void);
int OpenIMP_T23_HelixBs_Prepare(void) { return 0; }
