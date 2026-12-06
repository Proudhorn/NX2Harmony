/* bcx: the phone's BC conversion (SW5 HarmonyOS port: Maleoon 935 has no BC) as a PC library and CLI. */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { BCX_NOT_BC = 0, BCX_ETC2_RGB8, BCX_ETC2_RGBA8, BCX_R8, BCX_RG8, BCX_RGBA16F, BCX_E5B9G9R9 };

/* What the phone uploads for NVN format fmt (0x41-0x50): kind, bytes for w x h texels, the name. e5: BC6H_UFLOAT (0x50)
   goes to E5B9G9R9 (the default: TOTK_OHOS_BC6_E5 unset and the device samples E5B9G9R9), else RGBA16F. */
int bcx_fmt_kind(uint32_t fmt, int e5);
const char *bcx_kind_name(int kind);
size_t bcx_out_size(uint32_t fmt, uint32_t w, uint32_t h, int e5);
size_t bcx_block_bytes(uint32_t fmt);
/* One subresource: w x h texels of BC block rows at src, block row pitch `pitch` bytes -> out (bcx_out_size bytes), byte
   for byte what vk_res.c bc_to_etc / bc6_to_e5 / nvn_bc_decode write into the staging buffer. quality:
   TOTK_OHOS_ETC_QUALITY (phone default 0). 0 on success. */
int bcx_transcode(uint32_t fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint8_t *out, int e5, int quality);
int bcx_decode_rgba(uint32_t fmt, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint8_t *out);
extern int bcx_threads_value;   /* threads a subresource's ETC2 bands run on (1: the caller only) */
