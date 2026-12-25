/* link stubs for fs_pm2307_test.c (#2307): FS paths the test never reaches */
int IMP_ISP_LDC_OfflineCreateJob(void) { return -1; }
int IMP_ISP_LDC_OfflineDestroyJob(void) { return -1; }
int IMP_ISP_LDC_OfflineInit(void) { return -1; }
int IMP_ISP_LDC_OfflineSubmitTask(void) { return -1; }
int IMP_ISP_LDC_OfflineUpdateLutToJob(void) { return -1; }
int IMP_ISP_LDC_SetMode(void) { return -1; }
int IMP_MemPool_GetById(void) { return -1; }
int OpenIMP_T32_LdcParFileCheck(void) { return 0; }
#ifdef PLATFORM_T33
/* T33 software rotation (not armed in this test) */
int nv12_rotate(void) { return -1; }
int nv12_rotate_get_impl(void) { return 0; }
int nv12_rotate_out_dims(void) { return -1; }
#endif
