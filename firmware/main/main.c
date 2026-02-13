#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#define GPIO_OUTPUT_PIN    GPIO_NUM_23
#define GPIO_ONBOARD_LED   GPIO_NUM_2

static const char *TAG = "app";

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32 application started");

    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << GPIO_OUTPUT_PIN) | (1ULL << GPIO_ONBOARD_LED),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    gpio_set_level(GPIO_OUTPUT_PIN, 0);
    gpio_set_level(GPIO_ONBOARD_LED, 0);

    while (1) {
        gpio_set_level(GPIO_OUTPUT_PIN, 1);
        gpio_set_level(GPIO_ONBOARD_LED, 1);
        vTaskDelay(pdMS_TO_TICKS(100));

        gpio_set_level(GPIO_OUTPUT_PIN, 0);
        gpio_set_level(GPIO_ONBOARD_LED, 0);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
