/* SPDX-License-Identifier: MIT */
#pragma once

/* From now on windows with vsync off get their pictures back as soon as there is a newer one (present.m). Only once, and not at
 * all where CoreAnimation is not as expected. */
void malum_present_at_once(void);
