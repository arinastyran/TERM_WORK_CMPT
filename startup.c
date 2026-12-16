#include <stdint.h>

// Объявление внешних символов
extern uint32_t _stack_top, _data_flash, _data_start, _data_end, _bss_start, _bss_end;
void Reset_Handler(void);
void TIM2_IRQHandler(void);
int main(void);

// Обработчик прерываний (бесконечный цикл при непредвиденном прерывании)
void Default_Handler(void)
{
    for (;;) {}
}

// Таблица векторов прерываний, размещаемая в начале флеш-памяти (адрес 0x08000000)
__attribute__((section(".vectors"), used))
const uintptr_t vectors[98] = {
    [0] = (uintptr_t)&_stack_top,          // Вектор 0: Начальное значение указателя стека (MSP)
    [1] = (uintptr_t)Reset_Handler,        // Вектор 1: Адрес обработчика сброса (Reset)
    [2 ... 43] = (uintptr_t)Default_Handler, // Векторы 2-43: Обработчики по умолчанию для системных прерываний
    [44] = (uintptr_t)TIM2_IRQHandler,     // Вектор 44: Переопределение для нашего прерывания TIM2
    [45 ... 97] = (uintptr_t)Default_Handler // Остальные векторы периферии
};

void Reset_Handler(void)
{
    // Установка указателя на таблицу векторов 
    *(volatile uint32_t *)0xE000ED08 = (uint32_t)(uintptr_t)vectors;
    
    // Копирование инициализированных данных (.data) из Flash-памяти в оперативную (RAM)
    uint32_t *source = &_data_flash;
    for (uint32_t *word = &_data_start; word < &_data_end; ++word) {
        *word = *source++;
    }
    
    // Обнуление неинициализированных данных (.bss) в оперативной памяти
    for (uint32_t *word = &_bss_start; word < &_bss_end; ++word) {
        *word = 0;
    }
    
    // Передача управления основной функции программы
    main();
    
    // Если main() по какой-то причине завершилась, уходим в бесконечный цикл
    Default_Handler();
}