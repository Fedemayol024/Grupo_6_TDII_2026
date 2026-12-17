/**
 * @file SysConfig.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de la configuración del sistema: reloj, GPIO, DMA y periféricos de la HAL.
 * @details Reúne en un solo módulo todo lo que depende de la HAL y de la configuración de CubeMX: los
 *          manejadores de los periféricos, la configuración del reloj y la inicialización de cada
 *          periférico. Así main.c queda solo con el arranque y el lazo principal.
 *
 *          Configuración resumida:
 *          - Reloj de 180 MHz (HSE de 8 MHz en bypass y PLL), APB1 a 45 MHz y APB2 a 90 MHz.
 *          - ADC1 con DMA y TIM2 a 10 kHz (micrófono), TIM3 con tick de 1 µs (1-Wire) y TIM4 con PWM de
 *            25 kHz (ventilador).
 *          - I2C1 a 100 kHz, SPI3 (tarjeta SD), SPI5 (pantalla TFT), USART3 (consola) y USART6 (Bluetooth).
 * @note Las funciones de inicialización son las generadas por CubeMX, sin cambios. Si se vuelve a
 *       generar el código desde CubeMX, main.c recupera esas funciones y los manejadores quedan
 *       definidos dos veces: hay que dejar main.c como está ahora.
 * @version 1.0
 * @date 2026
 */
#ifndef SYSCONFIG_H
#define SYSCONFIG_H

#include "main.h"

/**
 * @name Manejadores de los periféricos
 * @brief Definidos en SysConfig.c. Los demás módulos los usan con extern o los reciben por parámetro.
 * @{
 */
extern ADC_HandleTypeDef  hadc1;       /**< ADC1: micrófono (canal 3). */
extern DMA_HandleTypeDef  hdma_adc1;   /**< DMA2 stream 0 del ADC1. */
extern I2C_HandleTypeDef  hi2c1;       /**< I2C1: sensores y RTC. */
extern SPI_HandleTypeDef  hspi3;       /**< SPI3: tarjeta SD. */
extern SPI_HandleTypeDef  hspi5;       /**< SPI5: pantalla TFT. */
extern TIM_HandleTypeDef  htim2;       /**< TIM2: disparo del ADC a 10 kHz. */
extern TIM_HandleTypeDef  htim3;       /**< TIM3: tick de 1 µs del 1-Wire. */
extern TIM_HandleTypeDef  htim4;       /**< TIM4: PWM del ventilador. */
extern UART_HandleTypeDef huart3;      /**< USART3: consola (puerto virtual del ST-LINK). */
extern UART_HandleTypeDef huart6;      /**< USART6: Bluetooth (HC-05). */
/** @} */

/**
 * @brief Inicializa la HAL, el reloj y todos los periféricos.
 * @details Ejecuta, en este orden: HAL_Init, SystemClock_Config, GPIO, DMA, USART3, I2C1, SPI3, SPI5,
 *          FatFS, TIM3, TIM4, ADC1, TIM2 y USART6. Es el mismo orden que tenía main.c. Si algún paso
 *          falla se llama a Error_Handler y no se vuelve.
 * @note Llamar una sola vez, al principio de main(). La inicialización de FatFS no es de la HAL, pero
 *       se deja en el lugar que tenía en la secuencia original.
 */
void SysConfig_Init(void);

/**
 * @brief Configura el reloj del sistema a 180 MHz.
 * @details HSE de 8 MHz en modo bypass, PLL con M=4, N=180 y P=2, modo Over-Drive, latencia de flash 5,
 *          APB1 a 45 MHz (timers a 90 MHz) y APB2 a 90 MHz. Si falla algún paso llama a Error_Handler.
 * @note SysConfig_Init() ya la llama; queda pública por si hace falta volver a configurar el reloj.
 */
void SystemClock_Config(void);

#endif /* SYSCONFIG_H */
