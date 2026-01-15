#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"

// Переключатель режима (фиксация)
#define MODE_SWITCH_PIN 21  // GPIO для переключателя режима

// Пины для кнопок на ESP32
#define BTN_SWITCH_LED 1    // GPIO 1 для переключения светодиодов
#define BTN_RUN_LED 2       // GPIO 2 для бегущего огонька

// Пины для 74HC595 (управление светодиодами)
#define DS_PIN 4           // DS пин данных
#define STCP_PIN 5         // STCP пин защёлки
#define SHCP_PIN 6         // SHCP тактовый пин

// Пины для 74HC165 (чтение кнопок)
#define PL_PIN 10          // PL (Parallel Load)
#define Q7_PIN 11          // Q7 - последовательный выход данных
#define CP_PIN 12          // CP - тактовый вход
#define CE_PIN 13          // CE (Clock Enable)

// Константы
#define POLLING_INTERVAL_MS 10  // Интервал опроса
#define DEBOUNCE_MS 50          // Время антидребезга

static const char *TAG = "LED_CONTROL";

// Мьютекс для защиты доступа к 74HC595 и current_led_state
static SemaphoreHandle_t led_mutex = NULL;

// Флаги режимов
static volatile bool running_light_mode = false;
static volatile bool is_165_mode_active = false;
static uint8_t current_led_state = 0x00;
static uint8_t manual_led_position = 0x80;
static uint8_t running_light_position = 0x01;

// Функция для отправки данных в 74HC595 (MSB first)
// ВНИМАНИЕ: Эта функция должна вызываться только с захваченным мьютексом!
static void send_to_595_unsafe(uint8_t data)
{
    for (int i = 0; i < 8; i++)
    {
        gpio_set_level(DS_PIN, (data >> (7 - i)) & 1);
        gpio_set_level(SHCP_PIN, 1);
        gpio_set_level(SHCP_PIN, 0);
    }
    
    gpio_set_level(STCP_PIN, 1);
    gpio_set_level(STCP_PIN, 0);
    current_led_state = data;
}

// Потокобезопасная функция для отправки данных в 74HC595
void send_to_595(uint8_t data)
{
    if (xSemaphoreTake(led_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
    {
        send_to_595_unsafe(data);
        xSemaphoreGive(led_mutex);
    }
    else
    {
        ESP_LOGW(TAG, "Не удалось захватить мьютекс для send_to_595");
    }
}

// Функция для чтения данных из 74HC165
uint8_t read_from_165(void)
{
    uint8_t data = 0;
    
    gpio_set_level(PL_PIN, 0);
    esp_rom_delay_us(2);
    gpio_set_level(PL_PIN, 1);
    
    for (int i = 0; i < 8; i++)
    {
        int bit_value = gpio_get_level(Q7_PIN);
        data = (data << 1) | bit_value;
        
        gpio_set_level(CP_PIN, 1);
        esp_rom_delay_us(2);
        gpio_set_level(CP_PIN, 0);
    }
    
    return data;
}

// Включение/выключение 74HC165
void enable_165(bool enabled)
{
    gpio_set_level(CE_PIN, enabled ? 0 : 1);
}

// Проверка режима по переключателю
bool check_mode_switch(void)
{
    return gpio_get_level(MODE_SWITCH_PIN) == 1;
}

// Инициализация GPIO
void init_gpio(void)
{
    ESP_LOGI(TAG, "Инициализация GPIO...");
    
    // 1. Переключатель режима
    gpio_config_t mode_switch_conf = {
        .pin_bit_mask = (1ULL << MODE_SWITCH_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&mode_switch_conf);
    
    // 2. Кнопки на ESP32
    gpio_config_t btn_conf = {
        .pin_bit_mask = (1ULL << BTN_SWITCH_LED) | (1ULL << BTN_RUN_LED),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&btn_conf);
    
    // 3. 74HC595
    gpio_config_t out_595_conf = {
        .pin_bit_mask = (1ULL << DS_PIN) | (1ULL << STCP_PIN) | (1ULL << SHCP_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&out_595_conf);
    
    // 4. 74HC165
    gpio_config_t out_165_conf = {
        .pin_bit_mask = (1ULL << PL_PIN) | (1ULL << CP_PIN) | (1ULL << CE_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&out_165_conf);
    
    // 5. Вход Q7
    gpio_config_t in_165_conf = {
        .pin_bit_mask = (1ULL << Q7_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&in_165_conf);
    
    // Начальные состояния
    gpio_set_level(PL_PIN, 1);
    gpio_set_level(CP_PIN, 0);
    enable_165(false);
    
    // Тест (мьютекс ещё не создан, используем unsafe версию напрямую)
    ESP_LOGI(TAG, "Тест светодиодов...");
    for (int i = 0; i < 3; i++) {
        send_to_595_unsafe(0xAA);
        vTaskDelay(pdMS_TO_TICKS(200));
        send_to_595_unsafe(0x55);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    send_to_595_unsafe(0x00);
    
    ESP_LOGI(TAG, "Инициализация завершена");
}

// Задача обработки кнопок 74HC165
void hc165_task(void *pvParameters)
{
    uint8_t last_button_state = 0x00;
    uint8_t button_processed = 0x00;
    
    while (1)
    {
        if (is_165_mode_active)
        {
            uint8_t current_button_state = read_from_165();
            
            for (int i = 0; i < 8; i++)
            {
                uint8_t current_bit = (current_button_state >> i) & 1;
                uint8_t last_bit = (last_button_state >> i) & 1;
                uint8_t processed_bit = (button_processed >> i) & 1;
                
                // Если нажали (1→0) и еще не обрабатывали
                if (last_bit == 1 && current_bit == 0 && processed_bit == 0)
                {
                    // Защита мьютексом при изменении current_led_state и отправке
                    if (xSemaphoreTake(led_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
                    {
                        current_led_state ^= (1 << i);
                        send_to_595_unsafe(current_led_state);
                        xSemaphoreGive(led_mutex);
                        
                        ESP_LOGI(TAG, "74HC165: Кнопка %d нажата", i);
                    }
                    button_processed |= (1 << i);
                }
                
                // Если отпустили - сбрасываем флаг
                if (last_bit == 0 && current_bit == 1)
                {
                    button_processed &= ~(1 << i);
                }
            }
            
            last_button_state = current_button_state;
            vTaskDelay(pdMS_TO_TICKS(POLLING_INTERVAL_MS));
        }
        else
        {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

// Задача обработки кнопок ESP32
void esp32_buttons_task(void *pvParameters)
{
    uint8_t last_btn1_state = 1;
    uint8_t last_btn2_state = 1;
    uint32_t last_press_time_btn1 = 0;
    uint32_t last_press_time_btn2 = 0;
    
    while (1)
    {
        if (!is_165_mode_active)
        {
            uint32_t current_time = xTaskGetTickCount();
            
            // Кнопка 1 (SWITCH_LED)
            uint8_t current_btn1_state = gpio_get_level(BTN_SWITCH_LED);
            
            if (current_btn1_state == 0 && last_btn1_state == 1)
            {
                if ((current_time - last_press_time_btn1) > pdMS_TO_TICKS(DEBOUNCE_MS))
                {
                    if (xSemaphoreTake(led_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
                    {
                        running_light_mode = false;
                        current_led_state = manual_led_position;
                        send_to_595_unsafe(manual_led_position);
                        xSemaphoreGive(led_mutex);
                        
                        ESP_LOGI(TAG, "ESP32: SWITCH_LED - LED=0x%02X", manual_led_position);
                    }
                    
                    manual_led_position = manual_led_position >> 1;
                    if (manual_led_position == 0) manual_led_position = 0x80;
                    
                    last_press_time_btn1 = current_time;
                }
            }
            last_btn1_state = current_btn1_state;
            
            // Кнопка 2 (RUN_LED)
            uint8_t current_btn2_state = gpio_get_level(BTN_RUN_LED);
            
            if (current_btn2_state == 0 && last_btn2_state == 1)
            {
                if ((current_time - last_press_time_btn2) > pdMS_TO_TICKS(DEBOUNCE_MS))
                {
                    running_light_mode = !running_light_mode;
                    
                    if (running_light_mode)
                    {
                        ESP_LOGI(TAG, "ESP32: RUN_LED - запуск бегущего огонька");
                    }
                    else
                    {
                        if (xSemaphoreTake(led_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
                        {
                            send_to_595_unsafe(0x00);
                            current_led_state = 0;
                            xSemaphoreGive(led_mutex);
                        }
                        ESP_LOGI(TAG, "ESP32: RUN_LED - останов");
                    }
                    
                    last_press_time_btn2 = current_time;
                }
            }
            last_btn2_state = current_btn2_state;
            
            vTaskDelay(pdMS_TO_TICKS(POLLING_INTERVAL_MS));
        }
        else
        {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

// Задача бегущего огонька
void running_lights_task(void *pvParameters)
{
    while (1)
    {
        if (!is_165_mode_active && running_light_mode)
        {
            if (xSemaphoreTake(led_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
            {
                current_led_state = running_light_position;
                send_to_595_unsafe(running_light_position);
                xSemaphoreGive(led_mutex);
            }
            
            running_light_position = running_light_position << 1;
            if (running_light_position == 0) running_light_position = 0x01;
            
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        else
        {
            running_light_position = 0x01;
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

// Задача управления режимами
void mode_manager_task(void *pvParameters)
{
    bool last_mode = false;
    
    while (1)
    {
        bool current_mode = check_mode_switch();
        
        if (current_mode != last_mode)
        {
            is_165_mode_active = current_mode;
            
            if (current_mode)
            {
                ESP_LOGI(TAG, "Режим: 74HC165");
                running_light_mode = false;
                enable_165(true);
                vTaskDelay(pdMS_TO_TICKS(5));
                
                uint8_t init_state = read_from_165();
                ESP_LOGI(TAG, "Начальное состояние 74HC165: 0x%02X", init_state);
                
                if (xSemaphoreTake(led_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
                {
                    send_to_595_unsafe(0x00);
                    current_led_state = 0;
                    xSemaphoreGive(led_mutex);
                }
            }
            else
            {
                ESP_LOGI(TAG, "Режим: ESP32");
                enable_165(false);
                manual_led_position = 0x80;
                
                if (xSemaphoreTake(led_mutex, pdMS_TO_TICKS(100)) == pdTRUE)
                {
                    send_to_595_unsafe(0x00);
                    current_led_state = 0;
                    xSemaphoreGive(led_mutex);
                }
            }
            
            last_mode = current_mode;
        }
        
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Запуск приложения");
    
    init_gpio();
    
    // Создание мьютекса для защиты доступа к 74HC595
    led_mutex = xSemaphoreCreateMutex();
    if (led_mutex == NULL)
    {
        ESP_LOGE(TAG, "Не удалось создать мьютекс!");
        return;
    }
    ESP_LOGI(TAG, "Мьютекс создан");
    
    xTaskCreate(mode_manager_task, "mode_manager", 4096, NULL, 3, NULL);
    xTaskCreate(hc165_task, "hc165_task", 4096, NULL, 2, NULL);
    xTaskCreate(esp32_buttons_task, "esp32_buttons", 4096, NULL, 2, NULL);
    xTaskCreate(running_lights_task, "running_lights", 4096, NULL, 1, NULL);
    
    ESP_LOGI(TAG, "Система запущена");
    
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
