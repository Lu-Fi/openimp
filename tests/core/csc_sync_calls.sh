#!/bin/sh
# #2607: IMP_ISP_EnableSensor and IMP_ISP_EnableTuning of every library ask the driver for its CSC.
r=0
chk() {	# file, function, call
	awk -v f="$2" '$0 ~ "^(int|int32_t) " f "\\(" && !/;/ {p=1} p {print} p && /^}/ {exit}' "$1" | grep -qF "$3" ||
		{ echo "csc_sync_calls: $1: $2 without $3"; r=1; }
}
chk src/isp/isp_tseries.c IMP_ISP_EnableSensor 'ts_csc_sync(1);'
chk src/isp/isp_tseries.c IMP_ISP_EnableTuning 'ts_csc_sync(0);'
chk src/t40/openimp_p1.c IMP_ISP_EnableSensor 'OpenIMP_P3_CscSync(1);'
chk src/t40/openimp_p1.c IMP_ISP_EnableTuning 'OpenIMP_P3_CscSync(0);'
chk src/t32/openimp_t32_isp.c IMP_ISP_EnableSensor 'OpenIMP_T32_CscSync(1);'
chk src/t32/openimp_t32_tuning.c IMP_ISP_EnableTuning 'OpenIMP_T32_CscSync(0);'
[ $r = 0 ] && echo "csc_sync_calls: ok"
exit $r
