#ifndef __PMU_H__
#define __PMU_H__

#include "adb_bus.h"

typedef struct pmu_t {
    phys_addr_t base;
    adb_bus_t *adb_bus;
} pmu_t;

pmu_t *pmu_init (const char *path, phys_addr_t base);

int pmu_request(pmu_t *dev, uint8_t cmd,
                uint8_t in_len, uint8_t *in_data,
                uint8_t *out_len, uint8_t *out_data);

void pmu_get_rtc(void); /* get-rtc ( -- seconds-since-1904 ) */
void pmu_get_time(void);
void pmu_set_time(void);
void of_mac_secs_to_ansi(void); /* mac-secs->ansi ( seconds -- s m h day month year ) */
void of_ansi_to_mac_secs(void); /* ansi->mac-secs ( s m h day month year -- seconds ) */

#endif /* __PMU_H__ */
