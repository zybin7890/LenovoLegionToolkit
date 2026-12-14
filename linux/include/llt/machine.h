#pragma once
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    char model[192];
    char bios[128];
    char kernel[128];
} llt_machine_info;

void llt_read_machine(llt_machine_info *info);
#ifdef __cplusplus
}
#endif
