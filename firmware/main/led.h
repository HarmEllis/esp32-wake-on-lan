#pragma once

#include "esp_err.h"

typedef enum {
    LED_OFF,
    LED_CONNECTING,   /* slow blink: 500ms on, 500ms off */
    LED_CONNECTED,    /* solid on */
    LED_ERROR,        /* fast blink: 100ms on, 100ms off */
    LED_WOL_SENT,     /* triple flash then return to previous */
    LED_RESET_WARN,   /* fast blink: 50ms on, 50ms off (reset warning) */
    LED_RESET_CONFIRM,/* solid on (reset confirmed, about to reboot) */
} led_state_t;

/** Start the LED task on GPIO 2 */
esp_err_t led_init(void);

/** Set the LED state */
void led_set_state(led_state_t state);

/** Get the current LED state */
led_state_t led_get_state(void);
