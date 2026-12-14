#include "board.h"

// Макрос для прямого доступа к регистрам: база + смещение, приведение к указателю и разыменование
#define REG(base, offset) (*(volatile uint32_t *)((base) + (offset)))
// Макрос для создания битовой маски: сдвиг 1 на n позиций
#define BIT(n) (1u << (n))

// Базовые адреса периферии для STM32F4xx (согласно Reference Manual)
#define RCC    0x40023800u
#define GPIOA  0x40020000u
#define GPIOD  0x40020C00u
#define TIM2   0x40000000u
#define TIM5   0x40000C00u
#define USART2 0x40004400u
#define ADC1   0x40012000u

// Назначение пинов на порту D
enum { FAN_PIN = 3, ALARM_PIN = 2, DHT_PIN = 6, SAMPLE_PIN = 7 };
// Глобальная переменная системного времени (тикает в прерывании TIM2)
static volatile uint32_t milliseconds;

// Функция настройки режима работы пина (0: вход, 1: выход, 2: альт. функция, 3: аналог)
static void gpio_mode(uint32_t port, unsigned pin, unsigned mode)
{
    unsigned shift = 2u * pin; // Каждый пин занимает 2 бита в регистре MODER
    // Очищаем 2 бита пина и записываем новый режим
    REG(port, 0x00) = (REG(port, 0x00) & ~(3u << shift)) | (mode << shift);
}

// Функция записи состояния в порт (использует регистр BSRR для атомарности)
static void gpio_write(uint32_t port, unsigned mask, bool on)
{
    // Если on=true, записываем в младшие 16 бит (установка 1). 
    // Если on=false, записываем в старшие 16 бит (сброс в 0).
    REG(port, 0x18) = on ? mask : mask << 16;
}

// Функция настройки и запуска таймера
static void timer_start(uint32_t timer, unsigned reload, bool irq)
{
    REG(timer, 0x28) = 15;  // PSC (Prescaler): 16 МГц / (15+1) = 1 МГц (1 тик = 1 мкс)
    REG(timer, 0x2C) = reload; // ARR (Auto-Reload Register): значение, до которого считает таймер
    REG(timer, 0x14) = 1;   // EGR (Event Generation Register): бит UG=1 для немедленного обновления регистров
    REG(timer, 0x10) = 0;   // SR (Status Register): очистка флага прерывания
    REG(timer, 0x0C) = irq ? 1u : 0u; // DIER: разрешение прерывания по обновлению (если irq=true)
    REG(timer, 0x00) = 1;   // CR1: бит CEN=1, запуск счетчика
}

// Обработчик прерывания от TIM2 (срабатывает каждую 1 мс)
void TIM2_IRQHandler(void)
{
    REG(TIM2, 0x10) = 0; // Очистка флага прерывания UIF в регистре SR
    ++milliseconds;      // Инкремент системного времени
}

void board_init(void)
{
    // 1. Включение тактирования периферии через регистры RCC
    REG(RCC, 0x30) |= BIT(0) | BIT(3); // RCC_AHB1ENR: включаем тактирование GPIOA и GPIOD
    REG(RCC, 0x40) |= BIT(0) | BIT(3) | BIT(17); // RCC_APB1ENR: включаем TIM2, TIM5, USART2
    REG(RCC, 0x44) |= BIT(8); // RCC_APB2ENR: включаем ADC1
    (void)REG(RCC, 0x44); // Небольшая задержка (чтение регистра) для синхронизации шины
    
    outputs_write(false, false); // Гарантируем выключенное состояние исполнительных устройств
    
    // 2. Настройка пинов GPIOD на выход (режим 1)
    gpio_mode(GPIOD, ALARM_PIN, 1);  // PD2: Сигнализация (полив)
    gpio_mode(GPIOD, FAN_PIN, 1);    // PD3: Вентилятор
    gpio_mode(GPIOD, SAMPLE_PIN, 1); // PD7: Управление питанием/чипом датчика
    for (unsigned pin = 12; pin <= 15; ++pin) {
        gpio_mode(GPIOD, pin, 1);    // PD12-PD15: Светодиоды (Green, Orange, Red, Blue)
    }
    
    // 3. Настройка кнопок и датчика DHT11 на порту D
    // PUPDR: настраиваем PD0 и PD1 на подтяжку к питанию (Pull-up, значение 01), т.к. кнопки активны по низкому уровню
    REG(GPIOD, 0x0C) = (REG(GPIOD, 0x0C) & ~0xFu) | 0x5u;
    // OTYPER: настраиваем PD6 (DHT_PIN) как выход с открытым стоком (Open Drain, бит 6 = 1)
    REG(GPIOD, 0x04) |= BIT(DHT_PIN);
    gpio_write(GPIOD, BIT(DHT_PIN), true); // Подтягиваем линию данных DHT11 к питанию
    gpio_mode(GPIOD, DHT_PIN, 1);          // Режим выхода для инициации измерения

    // 4. Настройка АЦП (ADC1) для чтения потенциометра (PA1 = канал 1)
    gpio_mode(GPIOA, 1, 3); // PA1 в аналоговый режим (mode 3)
    REG(ADC1, 0x10) = 4u << 3; // SMPR2: время выборки для канала 1 = 84 цикла (для стабильности)
    REG(ADC1, 0x34) = 1;       // SQR3: в регулярной последовательности только 1 канал (канал 1)
    REG(ADC1, 0x08) = 1;       // CR2: бит ADON=1, включение АЦП
    
    // 5. Настройка USART2 для отладочного вывода (TX = PA2)
    gpio_mode(GPIOA, 2, 2);          // PA2 в режим альтернативной функции (mode 2)
    REG(GPIOA, 0x20) |= 7u << 8;     // AFRL: выбор альтернативной функции 7 (USART2_TX) для пина 2
    REG(USART2, 0x08) = 139;         // BRR: расчет делителя для 115200 бод при 16 МГц (16000000 / 115200 ≈ 139)
    REG(USART2, 0x0C) = BIT(13) | BIT(3); // CR1: включение приемника (RE), передатчика (TE) и USART (UE)

    // 6. Инициализация таймеров
    timer_start(TIM5, UINT32_MAX, false); // TIM5: свободный счетчик для задержек в мкс (без прерываний)
    timer_start(TIM2, 999, true);         // TIM2: счетчик до 999 + 1 тик = 1000 мкс = 1 мс (с прерыванием)
    REG(0xE000E100u, 0) = BIT(28);        // NVIC_ISER0: разрешение прерывания TIM2 (IRQ номер 28) в контроллере прерываний
}

uint32_t clock_ms(void)
{
    return milliseconds; // Возврат текущего значения системного времени
}

unsigned buttons_read(void)
{
    // Чтение кнопок на PD0/PD1. Инверсия (~), т.к. кнопки подтянуты к VCC и дают 0 при нажатии
    unsigned external_pressed = ~REG(GPIOD, 0x10) & 3u; 
    // Чтение кнопки USER на PA0 (активна по высокому уровню). Объединение в одну маску
    return (REG(GPIOA, 0x10) & 1u) | (external_pressed << 1);
}

unsigned knob_read(void)
{
    REG(ADC1, 0x08) |= BIT(30); // CR2: установка бита SWSTART для запуска преобразования АЦП
    uint32_t started = REG(TIM5, 0x24); // Запоминаем текущее время в мкс для таймаута
    // Ожидание флага EOC (End of Conversion, бит 1 в SR)
    while (!(REG(ADC1, 0x00) & BIT(1))) {
        // Если прошло больше 1000 мкс (1 мс), прерываем ожидание во избежание зависания
        if (REG(TIM5, 0x24) - started >= 1000u) {
            return UINT32_MAX;
        }
    }
    return REG(ADC1, 0x4C); // Возврат значения из регистра данных ADC_DR
}

// Вспомогательная функция: проверка высокого уровня на линии DHT11
static bool dht_high(void)
{
    return (REG(GPIOD, 0x10) & BIT(DHT_PIN)) != 0;
}

// Вспомогательная функция: ожидание изменения уровня на линии DHT11 с таймаутом
static bool dht_wait(bool high)
{
    uint32_t start = REG(TIM5, 0x24); // Запоминаем время начала ожидания
    while (dht_high() != high) {
        // Таймаут 130 мкс (максимальная длительность бита '1' у DHT11 ~70 мкс, 130 мкс с запасом)
        if (REG(TIM5, 0x24) - start >= 130u) {
            return false; // Возврат false при ошибке связи
        }
    }
    return true;
}

// Основная функция чтения данных с датчика DHT11 (протокол bit-banging)
static bool dht_read(Climate *climate)
{
    uint8_t bytes[5] = {0}; // Массив для 5 байт данных (влажность целая, влажность дробная, темп. целая, темп. дробная, контрольная сумма)
    
    // 1. Инициация измерения: хост тянет линию к земле минимум на 18 мс
    gpio_write(GPIOD, BIT(DHT_PIN), false);
    uint32_t start = REG(TIM5, 0x24);
    while (REG(TIM5, 0x24) - start < 20000u) {} // Задержка ~20 мс
    
    // 2. Хост отпускает линию, ждет ответа датчика
    gpio_write(GPIOD, BIT(DHT_PIN), true);
    // Ожидаем последовательность: датчик тянет к 0 (80 мкс), затем к 1 (80 мкс), затем снова к 0 (готовность к данным)
    if (!dht_wait(true) || !dht_wait(false) || !dht_wait(true) || !dht_wait(false)) {
        return false;
    }

    // 3. Чтение 40 бит данных
    for (unsigned bit = 0; bit < 40; ++bit) {
        if (!dht_wait(true)) return false; // Ожидаем начала бита (линия поднимается в 1)
        uint32_t rise = REG(TIM5, 0x24);   // Фиксируем время подъема
        if (!dht_wait(false)) return false; // Ожидаем конца бита (линия падает в 0)
        
        // Если длительность высокого уровня >= 48 мкс, это бит '1', иначе '0'
        bytes[bit / 8] = (uint8_t)((bytes[bit / 8] << 1) |
                                  (REG(TIM5, 0x24) - rise >= 48u));
    }

    // 4. Проверка контрольной суммы: сумма первых 4 байт должна равняться 5-му байту
    uint8_t sum = (uint8_t)(bytes[0] + bytes[1] + bytes[2] + bytes[3]);
    // Дополнительная проверка на адекватность данных (влажность <= 100%, температура <= 80°C)
    if (sum != bytes[4] || bytes[0] > 100u || bytes[2] > 80u) {
        return false;
    }
    
    // 5. Заполнение структуры результата
    climate->humidity = bytes[0]; // Целая часть влажности
    // Обработка отрицательной температуры (старший бит 3-го байта)
    climate->temperature = (bytes[3] & 0x80u) ? -(int)bytes[2] : bytes[2];
    return true;
}

bool climate_read(Climate *climate)
{
    gpio_write(GPIOD, BIT(SAMPLE_PIN), true); // Включение цепи датчика (если SAMPLE_PIN управляет питанием)
    bool valid = dht_read(climate);           // Чтение данных
    gpio_write(GPIOD, BIT(SAMPLE_PIN), false); // Отключение цепи для экономии энергии
    return valid;
}

void outputs_write(bool fan, bool alarm)
{
    gpio_write(GPIOD, BIT(FAN_PIN), fan);    // Установка состояния вентилятора
    gpio_write(GPIOD, BIT(ALARM_PIN), alarm); // Установка состояния сигнализации
}

void indicators_write(unsigned mask)
{
    unsigned leds = GREEN | ORANGE | RED | BLUE; // Маска всех светодиодов
    // Атомарная запись: биты из mask устанавливаются в 1, биты из (~mask) сбрасываются в 0
    REG(GPIOD, 0x18) = (mask & leds) | ((leds & ~mask) << 16);
}

void serial_text(const char *text)
{
    while (*text) { // Пока не достигнут нулевой терминатор строки
        while (!(REG(USART2, 0) & BIT(7))) {} // Ожидание флага TXE (Transmit Data Register Empty)
        REG(USART2, 0x04) = (uint8_t)*text++; // Запись символа в регистр данных DR
    }
}

void serial_int(int value)
{
    char digits[12]; // Буфер для строки (макс. 10 цифр + знак + '\0')
    unsigned index = sizeof(digits) - 1;
    unsigned magnitude = (unsigned)value;
    digits[index] = '\0';
    
    if (value < 0) {
        magnitude = 0u - magnitude; // Получаем модуль числа для отрицательных значений
    }
    
    // Поразрядное получение цифр с конца (остаток от деления на 10)
    do {
        digits[--index] = (char)('0' + magnitude % 10u);
        magnitude /= 10u;
    } while (magnitude);
    
    if (value < 0) {
        digits[--index] = '-'; // Добавляем знак минуса
    }
    serial_text(&digits[index]); // Отправка полученной строки
}