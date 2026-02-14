#include "led.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#define LED_GPIO GPIO_NUM_2

static led_state_t s_state = LED_OFF;
static led_state_t s_prev_state = LED_OFF;

void led_set_state(led_state_t state)
{
    if (state == LED_WOL_SENT) {
        s_prev_state = s_state;
    }
    s_state = state;
}

led_state_t led_get_state(void)
{
    return s_state;
}

static void led_task(void *arg)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf);

    while (1) {
        switch (s_state) {
        case LED_OFF:
            gpio_set_level(LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
            break;

        case LED_CONNECTING:
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(500));
            gpio_set_level(LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(500));
            break;

        case LED_CONNECTED:
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(100));
            break;

        case LED_ERROR:
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(100));
            gpio_set_level(LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
            break;

        case LED_WOL_SENT:
            for (int i = 0; i < 3; i++) {
                gpio_set_level(LED_GPIO, 1);
                vTaskDelay(pdMS_TO_TICKS(100));
                gpio_set_level(LED_GPIO, 0);
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            s_state = s_prev_state;
            break;

        case LED_RESET_WARN:
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(50));
            gpio_set_level(LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(50));
            break;

        case LED_RESET_CONFIRM:
            gpio_set_level(LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(100));
            break;
        }
    }
}

esp_err_t led_init(void)
{
    BaseType_t ret = xTaskCreate(led_task, "led", 2048, NULL, 2, NULL);
    return ret == pdPASS ? ESP_OK : ESP_FAIL;
}
