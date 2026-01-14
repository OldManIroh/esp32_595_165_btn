#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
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

// Флаги режимов
static volatile bool running_light_mode = false;    // Режим бегущего огонька
static volatile bool is_165_mode_active = false;    // Режим 74HC165 активен
static uint8_t current_led_state = 0x00;           // Текущее состояние светодиодов
static uint8_t manual_led_position = 0x80;         // Позиция для ручного переключения
static uint8_t running_light_position = 0x01;      // Позиция бегущего огонька

// Функция для отправки данных в 74HC595 (MSB first)
void send_to_595(uint8_t data)
{
    for (int i = 0; i < 8; i++)
    {
        // Устанавливаем бит данных (MSB first)
        gpio_set_level(DS_PIN, (data >> (7 - i)) & 1);
        
        // Тактируем сдвиг
        gpio_set_level(SHCP_PIN, 1);
        gpio_set_level(SHCP_PIN, 0);
    }
    
    // Защелкиваем данные
    gpio_set_level(STCP_PIN, 1);
    gpio_set_level(STCP_PIN, 0);
    
    // Сохраняем текущее состояние
    current_led_state = data;
}

// Функция для чтения данных из 74HC165
uint8_t read_from_165(void)
{
    uint8_t data = 0;
    
    // 1. Загружаем параллельные данные
    gpio_set_level(PL_PIN, 0);
    gpio_set_level(PL_PIN, 1);
    
    // 2. Читаем 8 бит (MSB first)
    for (int i = 0; i < 8; i++)
    {
        // Считываем текущий бит
        int bit_value = gpio_get_level(Q7_PIN);
        
        // Формируем байт
        data = (data << 1) | bit_value;
        
        // Тактируем сдвиг
        gpio_set_level(CP_PIN, 1);
        gpio_set_level(CP_PIN, 0);
    }
    
    return data;
}

// Включение/выключение 74HC165
void enable_165(bool enabled)
{
    // CE активен в низком уровне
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
    
    // 1. Настройка переключателя режима
    gpio_config_t mode_switch_conf = {
        .pin_bit_mask = (1ULL << MODE_SWITCH_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&mode_switch_conf);
    
    // 2. Настройка кнопок на ESP32
    gpio_config_t btn_conf = {
        .pin_bit_mask = (1ULL << BTN_SWITCH_LED) | (1ULL << BTN_RUN_LED),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&btn_conf);
    
    // 3. Настройка пинов для 74HC595 (все выходы)
    gpio_config_t out_595_conf = {
        .pin_bit_mask = (1ULL << DS_PIN) | (1ULL << STCP_PIN) | (1ULL << SHCP_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&out_595_conf);
    
    // 4. Настройка пинов для 74HC165
    gpio_config_t out_165_conf = {
        .pin_bit_mask = (1ULL << PL_PIN) | (1ULL << CP_PIN) | (1ULL << CE_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&out_165_conf);
    
    // 5. Настройка входа Q7 для 74HC165
    gpio_config_t in_165_conf = {
        .pin_bit_mask = (1ULL << Q7_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&in_165_conf);
    
    // 6. Установка начальных состояний
    gpio_set_level(PL_PIN, 1);
    gpio_set_level(CP_PIN, 0);
    enable_165(false); // По умолчанию выключен
    
    // 7. Тест светодиодов
    ESP_LOGI(TAG, "Тест светодиодов...");
    for (int i = 0; i < 3; i++) {
        send_to_595(0xAA);
        vTaskDelay(pdMS_TO_TICKS(200));
        send_to_595(0x55);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    send_to_595(0x00);
    
    ESP_LOGI(TAG, "Инициализация завершена");
}

// Задача обработки кнопок 74HC165
void hc165_task(void *pvParameters)
{
    uint8_t last_button_state = 0xFF;
    uint8_t button_processed = 0xFF;
    char bit_string[9];
    
    while (1)
    {
        if (is_165_mode_active)
        {
            // Читаем состояние кнопок
            uint8_t current_button_state = read_from_165();
            
            // Проверяем каждую кнопку отдельно
            for (int i = 0; i < 8; i++)
            {
                uint8_t current_bit = (current_button_state >> i) & 1;
                uint8_t last_bit = (last_button_state >> i) & 1;
                uint8_t processed_bit = (button_processed >> i) & 1;
                
                // Если кнопка была отпущена (1) и стала нажата (0) и еще не обработана
                if (last_bit == 1 && current_bit == 0 && processed_bit == 0)
                {
                    // Переключаем соответствующий светодиод
                    current_led_state ^= (1 << i);
                    
                    // Устанавливаем флаг обработки
                    button_processed |= (1 << i);
                    
                    ESP_LOGI(TAG, "74HC165: Кнопка %d нажата", i);
                    
                    // Формируем строку битов
                    for (int j = 0; j < 8; j++) {
                        bit_string[j] = (current_led_state >> (7 - j)) & 1 ? '1' : '0';
                    }
                    bit_string[8] = '\0';
                    
                    ESP_LOGI(TAG, "74HC165: Светодиоды: 0x%02X (биты: %s)", 
                             current_led_state, bit_string);
                    
                    // Обновляем светодиоды
                    send_to_595(current_led_state);
                }
                
                // Если кнопка была нажата (0) и стала отпущена (1) - сбрасываем флаг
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
            // Если режим не активен, ждем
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
            
            // Обработка кнопки BTN_SWITCH_LED
            uint8_t current_btn1_state = gpio_get_level(BTN_SWITCH_LED);
            
            if (current_btn1_state == 0 && last_btn1_state == 1)
            {
                if ((current_time - last_press_time_btn1) > pdMS_TO_TICKS(DEBOUNCE_MS))
                {
                    // Останавливаем бегущий огонек
                    running_light_mode = false;
                    
                    // Переключаем светодиод
                    current_led_state = manual_led_position;
                    send_to_595(manual_led_position);
                    
                    ESP_LOGI(TAG, "ESP32: SWITCH_LED - LED=0x%02X", manual_led_position);
                    
                    // Обновляем позицию для следующего нажатия
                    manual_led_position = manual_led_position >> 1;
                    if (manual_led_position == 0) manual_led_position = 0x80;
                    
                    last_press_time_btn1 = current_time;
                }
            }
            last_btn1_state = current_btn1_state;
            
            // Обработка кнопки BTN_RUN_LED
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
                        send_to_595(0x00);
                        current_led_state = 0;
                        ESP_LOGI(TAG, "ESP32: RUN_LED - останов бегущего огонька");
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
            // Бегущий огонёк (справа налево)
            current_led_state = running_light_position;
            send_to_595(running_light_position);
            
            running_light_position = running_light_position << 1;
            if (running_light_position == 0) running_light_position = 0x01;
            
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        else
        {
            // Если режим изменился, сбрасываем позицию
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
                ESP_LOGI(TAG, "Переключение в режим 74HC165");
                
                // Выключаем бегущий огонек
                running_light_mode = false;
                
                // Включаем 74HC165
                enable_165(true);
                vTaskDelay(pdMS_TO_TICKS(5));
                
                // Читаем начальное состояние и выключаем все светодиоды
                uint8_t init_state = read_from_165();
                ESP_LOGI(TAG, "Начальное состояние 74HC165: 0x%02X", init_state);
                
                send_to_595(0x00);
                current_led_state = 0;
            }
            else
            {
                ESP_LOGI(TAG, "Переключение в режим ESP32");
                
                // Выключаем 74HC165
                enable_165(false);
                
                // Сбрасываем состояния
                manual_led_position = 0x80;
                send_to_595(0x00);
                current_led_state = 0;
            }
            
            last_mode = current_mode;
        }
        
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Запуск приложения управления светодиодами");
    ESP_LOGI(TAG, "GPIO21: переключатель режима (0=ESP32, 1=74HC165)");
    ESP_LOGI(TAG, "GPIO1: переключение светодиода (режим ESP32)");
    ESP_LOGI(TAG, "GPIO2: бегущий огонек (режим ESP32)");
    
    init_gpio();
    
    // Создаем задачи
    xTaskCreate(mode_manager_task, "mode_manager", 4096, NULL, 3, NULL);
    xTaskCreate(hc165_task, "hc165_task", 4096, NULL, 2, NULL);
    xTaskCreate(esp32_buttons_task, "esp32_buttons", 4096, NULL, 2, NULL);
    xTaskCreate(running_lights_task, "running_lights", 4096, NULL, 1, NULL);
    
    ESP_LOGI(TAG, "Все задачи созданы, система запущена");
    
    // Основной цикл
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}