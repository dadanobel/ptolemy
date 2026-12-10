/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "pt_vsa100.h"

uint32_t case_read_pointer(const PtVsa100 *card) {
    return card->cmd[0x2c / 4];
}
