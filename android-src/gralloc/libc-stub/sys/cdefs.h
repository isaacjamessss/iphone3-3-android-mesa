/* minimal bionic-compatible stubs so AOSP HAL headers build with the bare arm-eabi gcc */
#pragma once
#ifdef __cplusplus
#define __BEGIN_DECLS extern "C" {
#define __END_DECLS }
#else
#define __BEGIN_DECLS
#define __END_DECLS
#endif
