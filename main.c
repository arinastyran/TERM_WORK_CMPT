#include "board.h"

// Константы времени (в миллисекундах)
enum { LONG_MS = 850, DEBOUNCE_MS = 30, AUTO_MS = 2500, ECO_MS = 10000 };
// Перечисление режимов работы системы
typedef enum { OFF, AUTO, MANUAL, ECO, SETTINGS } Mode;
// Перечисление настраиваемых параметров
typedef enum { TEMPERATURE, HUMIDITY, DURATION, PARAMETER_COUNT } Parameter;

// Структура для хранения состояния кнопки (машина состояний антидребезга)
typedef struct {
    bool raw, stable, long_sent; // raw: сырое чтение, stable: отфильтрованное, long_sent: флаг отправки события HOLD
    uint32_t changed, pressed;   // changed: время последнего изменения, pressed: время нажатия
} Button;
// Типы событий кнопки
typedef enum { NO_EVENT, CLICK, HOLD } Event;

// Значения параметров по умолчанию
enum { DEFAULT_TEMP_C = 28, DEFAULT_RH_PCT = 45, DEFAULT_RUN_S = 3 };

// Глобальные переменные с volatile для корректного отображения в STMViewer и доступа из прерываний
volatile uint8_t mode = AUTO; // Текущий режим работы
volatile uint8_t parameter;   // Индекс настраиваемого параметра в режиме SETTINGS
volatile uint8_t fan, alarm, eco_running; // Состояния исполнительных устройств и флаг работы в ECO
volatile int32_t temperature_threshold_c = DEFAULT_TEMP_C; // Порог температуры для включения вентилятора
volatile int32_t humidity_threshold_pct = DEFAULT_RH_PCT;  // Порог влажности для включения сигнализации (полива)
volatile int32_t run_duration_s = DEFAULT_RUN_S;           // Длительность работы устройств в ECO режиме (сек)
volatile int32_t temperature_adjust_c = DEFAULT_TEMP_C;    // "Черновик" настройки температуры (отображается в STMViewer)
volatile int32_t humidity_adjust_pct = DEFAULT_RH_PCT;     // "Черновик" настройки влажности
volatile int32_t duration_adjust_s = DEFAULT_RUN_S;        // "Черновик" настройки длительности
volatile uint32_t pot_adc;                                 // Сырое значение с АЦП потенциометра
volatile int32_t dht_temperature_c, dht_humidity_pct;      // Последние успешные показания датчика
volatile uint8_t dht_ok;                                   // Флаг успешности последнего опроса датчика
volatile uint32_t dht_poll_count;                          // Счетчик попыток опроса датчика

// Массивы указателей для удобного доступа к пороговым и настраиваемым значениям по индексу
static volatile int32_t *const thresholds[PARAMETER_COUNT] = {
    &temperature_threshold_c, &humidity_threshold_pct, &run_duration_s
};
static volatile int32_t *const adjustments[PARAMETER_COUNT] = {
    &temperature_adjust_c, &humidity_adjust_pct, &duration_adjust_s
};

static Mode resume = AUTO;       // Режим, в который нужно вернуться после выхода из OFF или SETTINGS
static unsigned initial_knob;    // Начальное значение АЦП при входе в настройку параметра
static bool knob_moved;          // Флаг значительного изменения положения потенциометра
static int32_t draft;            // Текущее черновое значение настраиваемого параметра
static uint32_t stop_at, next_poll, sensor_ready, next_adc; // Переменные для таймингов (deadline)

// Безопасное сравнение времени с учетом переполнения uint32_t (возвращает true, если now >= deadline)
static bool due(uint32_t now, uint32_t deadline)
{
    return (uint32_t)(now - deadline) < 0x80000000u;
}

// Машина состояний для обработки кнопок с антидребезгом и детекцией CLICK/HOLD
static Event button_event(Button *button, bool raw, uint32_t now, bool supports_hold)
{
    if (button->raw != raw) { // Если сырое состояние изменилось
        button->raw = raw;
        button->changed = now; // Запоминаем время изменения
    }
    // Если состояние стабилизировалось (прошло DEBOUNCE_MS без изменений)
    if (button->stable != raw && now - button->changed >= DEBOUNCE_MS) {
        button->stable = raw;
        if (raw) { // Если кнопка нажата
            button->pressed = now;
            button->long_sent = false;
        } else if (!button->long_sent) { // Если отпущена и это не было долгим нажатием
            return CLICK;
        }
    }
    // Если поддерживается HOLD, кнопка нажата, стабильна и прошло LONG_MS
    if (supports_hold && raw && button->stable && !button->long_sent &&
        now - button->pressed >= LONG_MS) {
        button->long_sent = true; // Гарантируем однократную генерацию события HOLD
        return HOLD;
    }
    return NO_EVENT;
}

// Функция управления исполнительными устройствами (обновляет глобальные переменные и GPIO)
static void act(bool ventilation, bool watering)
{
    fan = ventilation;
    alarm = watering;
    outputs_write(ventilation, watering);
}

// Вывод текущего настраиваемого параметра в последовательный порт
static void log_setting(void)
{
    static const char *const names[PARAMETER_COUNT] = {
        "TEMP_C", "MIN_RH_PCT", "ECO_RUN_S"
    };
    serial_text(names[parameter]);
    serial_text(" = ");
    serial_int(draft);
    serial_text("\r\n");
}

// Инициализация процесса настройки конкретного параметра
static void select_parameter(Parameter selection)
{
    parameter = selection;
    draft = *thresholds[parameter]; // Загружаем текущее пороговое значение в черновик
    *adjustments[parameter] = draft; // Синхронизируем для STMViewer
    initial_knob = knob_read(); // Запоминаем текущее положение потенциометра как точку отсчета
    if (initial_knob <= 4095u) {
        pot_adc = initial_knob;
    }
    knob_moved = false; // Сбрасываем флаг движения
    log_setting(); // Сообщаем в порт о начале настройки
}

// Смена режима работы системы
static void change_mode(Mode target, uint32_t now)
{
    static const char *const names[] = {"OFF", "AUTO", "MANUAL", "ECO", "SETTINGS"};
    if (mode == SETTINGS) {
        // При выходе из режима настроек применяем черновик к реальному порогу
        *adjustments[parameter] = *thresholds[parameter];
    }
    mode = target;
    eco_running = false; // Сброс флага экономичного режима
    act(false, false);   // Выключаем исполнительные устройства при смене режима
    next_poll = now;     // Сброс таймера опроса
    serial_text(names[mode]);
    serial_text("\r\n");
}

// Обработчик событий от кнопок в зависимости от текущего режима
static void handle_buttons(Event mode_key, Event set_key, Event user_key, uint32_t now)
{
    // Долгое нажатие MODE: включение/выключение системы
    if (mode_key == HOLD) {
        if (mode == OFF) {
            change_mode(resume, now); // Включение (возврат к последнему рабочему режиму)
        } else {
            if (mode != SETTINGS) {
                resume = mode; // Запоминаем текущий режим перед выключением
            }
            change_mode(OFF, now);
        }
        return;
    }
    if (mode == OFF) {
        return; // В выключенном состоянии другие кнопки игнорируются
    }

    // Логика режима настройки (SETTINGS)
    if (mode == SETTINGS) {
        if (mode_key == CLICK) {
            change_mode(resume, now); // Короткое нажатие MODE: выход из настроек без сохранения (или с сохранением, зависит от логики set_key)
        } else if (set_key == CLICK || set_key == HOLD) {
            *thresholds[parameter] = draft; // Сохраняем черновик в реальный порог
            if (set_key == HOLD || parameter == DURATION) {
                change_mode(resume, now); // Долгое нажатие SET или настройка длительности: выход из настроек
            } else {
                select_parameter((Parameter)(parameter + 1)); // Короткое нажатие SET: переход к следующему параметру
            }
        }
        return;
    }

    // Логика рабочих режимов
    if (mode_key == CLICK) {
        // Короткое нажатие MODE: циклическое переключение ECO -> AUTO -> MANUAL
        change_mode(mode == ECO ? AUTO : (Mode)(mode + 1), now);
        return;
    }
    if (set_key == HOLD) {
        // Долгое нажатие SET: вход в режим настройки, запоминаем текущий режим для возврата
        resume = mode;
        change_mode(SETTINGS, now);
        select_parameter(TEMPERATURE);
        return;
    }
    // Ручное управление в режиме MANUAL
    if (mode == MANUAL && (set_key == CLICK || user_key == CLICK)) {
        // set_key управляет вентилятором, user_key управляет сигнализацией (инверсия текущего состояния)
        act(fan != (set_key == CLICK), alarm != (user_key == CLICK));
    }
}

// Обновление значения настраиваемого параметра с помощью потенциометра (АЦП)
static void update_setting(uint32_t now)
{
    // Минимальные и максимальные допустимые значения для параметров
    static const int minimum[PARAMETER_COUNT] = {15, 20, 1};
    static const int maximum[PARAMETER_COUNT] = {40, 90, 9};
    
    if (!due(now, next_adc)) {
        return; // Ограничение частоты опроса АЦП (не чаще чем раз в 30 мс)
    }
    next_adc = now + 30u;
    
    unsigned sample = knob_read();
    if (sample > 4095u) {
        return; // Игнорируем ошибочные чтения АЦП
    }
    pot_adc = sample;
    if (initial_knob > 4095u) {
        initial_knob = sample; // Корректировка начальной точки при сбое
    }
    
    // Вычисление абсолютного изменения положения ручки
    unsigned motion = sample > initial_knob ? sample - initial_knob : initial_knob - sample;
    knob_moved = knob_moved || motion >= 40u; // Флаг срабатывает при изменении более чем на 40 единиц (гистерезис от дребезга АЦП)
    
    if (knob_moved) {
        unsigned span = (unsigned)(maximum[parameter] - minimum[parameter]);
        // Ограничение крайних значений и линейное масштабирование 0-4095 в диапазон min-max
        unsigned snapped = sample <= 24u ? 0u : (sample >= 4071u ? 4095u : sample);
        int value = minimum[parameter] + (int)((snapped * span + 2047u) / 4095u);
        
        if (value != draft) {
            draft = value;
            *adjustments[parameter] = draft; // Обновление для STMViewer
            log_setting(); // Вывод нового значения в порт
        }
    }
}

// Опрос датчика и применение логики автоматического управления
static void poll_climate(uint32_t now)
{
    if (!due(now, sensor_ready) || !due(now, next_poll)) {
        return; // Пропуск, если еще не пришло время опроса
    }
    sensor_ready = now + AUTO_MS; // Следующий опрос не ранее чем через AUTO_MS
    next_poll = now + (mode == ECO ? ECO_MS : AUTO_MS); // Интервал до следующей проверки логики
    
    Climate reading;
    ++dht_poll_count;
    if (!climate_read(&reading)) {
        dht_ok = 0;
        eco_running = false;
        act(false, false); // При ошибке датчика выключаем устройства во избежание неадекватного поведения
        serial_text("DHT11 error\r\n");
        return;
    }

    // Успешное чтение: обновление глобальных переменных для STMViewer
    dht_temperature_c = reading.temperature;
    dht_humidity_pct = (int32_t)reading.humidity;
    dht_ok = 1;
    
    // Логика управления: вентилятор включается, если температура ВЫШЕ порога; сигнализация, если влажность НИЖЕ порога
    act(reading.temperature > temperature_threshold_c,
        reading.humidity < (unsigned)humidity_threshold_pct);
        
    // Логика экономичного режима: если устройство включилось, засекаем время для принудительного отключения
    if (mode == ECO && (fan || alarm)) {
        eco_running = true;
        stop_at = clock_ms() + 1000u * (unsigned)run_duration_s;
    }
    
    // Отладочный вывод текущего состояния
    serial_text("T=");
    serial_int(reading.temperature);
    serial_text(" C RH=");
    serial_int((int)reading.humidity);
    serial_text(fan ? "% FAN=ON" : "% FAN=OFF");
    serial_text(alarm ? " ALARM=ON\r\n" : " ALARM=OFF\r\n");
}

// Обновление индикации светодиодами в зависимости от режима
static void show_mode(uint32_t now)
{
    static const unsigned mode_led[] = {0, GREEN, ORANGE, BLUE, 0}; // Соответствие режимов цветам
    static const unsigned setting_led[] = {GREEN, ORANGE, BLUE};    // Цвета для параметров настройки
    
    unsigned mask = mode_led[mode];
    if (mode == SETTINGS) {
        mask = RED; // В режиме настройки горит красный
        // Мигание цветом настраиваемого параметра с частотой 2 Гц (период 500 мс, половина периода 250 мс)
        if ((now / 250u) % 2u == 0) {
            mask |= setting_led[parameter];
        }
    }
    indicators_write(mask);
}

int main(void)
{
    board_init(); // Инициализация периферии
    sensor_ready = clock_ms() + 2500u; // Первая попытка опроса датчика через 2.5 сек после старта (время на стабилизацию DHT11)
    change_mode(AUTO, clock_ms()); // Старт в автоматическом режиме
    
    // Инициализация структур состояния кнопок
    Button mode_button = {0}, set_button = {0}, user_button = {0};
    
    for (;;) { // Бесконечный цикл
        uint32_t now = clock_ms();
        unsigned keys = buttons_read(); // Чтение сырых состояний кнопок
        
        // Обработка событий кнопок
        Event mode_key = button_event(&mode_button, (keys & MODE_KEY) != 0, now, true);
        Event set_key = button_event(&set_button, (keys & SET_KEY) != 0, now, true);
        Event user_key = button_event(&user_button, (keys & USER) != 0, now, false);
        
        handle_buttons(mode_key, set_key, user_key, now); // Реакция на нажатия
        
        if (mode == SETTINGS) {
            update_setting(now); // Обновление черновика настройки от потенциометра
        }
        
        if (mode == AUTO || mode == ECO) {
            // Проверка таймаута работы в ECO режиме
            if (eco_running && due(now, stop_at)) {
                eco_running = false;
                act(false, false); // Принудительное отключение устройств
            }
            poll_climate(now); // Опрос датчика и применение логики
        }
        
        show_mode(now); // Обновление светодиодов
        
        __asm__ volatile ("wfi"); // Переход в режим ожидания (Wait For Interrupt) для экономии энергии до следующего прерывания
    }
}