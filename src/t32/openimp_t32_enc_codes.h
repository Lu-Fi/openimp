/* T32 / T33 encoder API return codes (vendor T32 2.2.0 / T33 2.0.2.1 imp_encoder.c, lui 0x8004 + ori); one copy
 * for openimp_t32_encoder.c and openimp_t32_enc_e1.c (#2266, review E3-21 / P13) */
#ifndef OPENIMP_T32_ENC_CODES_H
#define OPENIMP_T32_ENC_CODES_H

#define T32_ENC_API_CHNS    16                  /* vendor: slti a0,16 in every channel call */
#define T32_ENC_API_GROUPS  12                  /* vendor RegisterChn: slti a0,12 */
#define T32_ENC_ERR_CHN     ((int)0x80040001)   /* channel number out of range */
#define T32_ENC_ERR_PARAM   ((int)0x80040002)   /* bad argument (group out of range, pack not of this channel) */
#define T32_ENC_ERR_NOCHN   ((int)0x80040008)   /* channel not created (PollingStream: not registered) */
#define T32_ENC_ERR_NULL    ((int)0x80040010)   /* NULL argument (GetChnAttr) */
#define T32_ENC_ERR_MODE    ((int)0x80040080)   /* wrong channel type / state */
#define T32_ENC_ERR_NOBUF   ((int)0x80040400)   /* GetStream: no stream */
#define T32_ENC_ERR_TIMEOUT ((int)0x80044000)   /* PollingStream / StopRecvPic: wait ended */
#define T32_ENC_ERR_NODEV   ((int)0x80048000)   /* StartRecvPic: no bound source */

#endif
