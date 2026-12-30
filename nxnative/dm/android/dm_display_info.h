#pragma once
#include <stdint.h>

// The Activity's current Android Display.Mode. Its nominal rate and ARR
// capability do not tell us whether the external link is operating in VRR.
typedef struct {
    int valid, display_id, mode_id, arr;  // ARR capability: -1 unknown, 0 no, 1 yes
    uint64_t refresh_ns, generation;
} dm_display_info;

dm_display_info dm_front_display_info(void);
int dm_menu_display_pacing(void);
