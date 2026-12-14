#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h> // Подключение типов bool, true, false
#include <stdint.h>  // Подключение точных типов данных (uint32_t и т.д.)

// Битовые маски для кнопок (используются для побитового ИЛИ при чтении)
enum { USER = 1u << 0, MODE_KEY = 1u << 1, SET_KEY = 1u << 2 };
// Битовые маски для светодиодов (номера пинов PD12-PD15)
enum { GREEN = 1u << 12, ORANGE = 1u << 13, RED = 1u << 14, BLUE = 1u << 15 };

// Структура для хранения данных о климате
typedef struct {
    int temperature;     // Температура в градусах Цельсия
    unsigned humidity;   // Относительная влажность в процентах
} Climate;

// Прототипы функций аппаратного уровня (реализованы в board.c)
void board_init(void);                       // Инициализация всей периферии МК
uint32_t clock_ms(void);                     // Возвращает системное время в миллисекундах
unsigned buttons_read(void);                 // Читает состояние всех кнопок (возвращает битовую маску)
unsigned knob_read(void);                    // Читает значение с аналогового потенциометра (АЦП)
bool climate_read(Climate *climate);         // Опрос датчика DHT11, запись данных в структуру
void outputs_write(bool fan, bool alarm);    // Управление реле/транзисторами вентилятора и сигнализации
void indicators_write(unsigned mask);        // Управление светодиодами по битовой маске
void serial_text(const char *text);          // Отправка строки через USART2 (для отладки/STMViewer)
void serial_int(int value);                  // Отправка целого числа через USART2

#endif // BOARD_H