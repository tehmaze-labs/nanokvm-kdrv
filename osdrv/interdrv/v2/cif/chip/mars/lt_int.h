/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * LT-INT: HDMI bridge interrupt counter of the NanoKVM (/proc/lt_int).
 *
 * Copyright (C) 2026 The nanokvm-kdrv authors
 */
#ifndef __CIF_LT_INT_H__
#define __CIF_LT_INT_H__

#include <linux/types.h>

struct device;

void cif_lt_int_register(struct device *dev);
void cif_lt_int_unregister(void);
bool cif_lt_int_uses_gpio(int gpio);

#endif /* __CIF_LT_INT_H__ */
