/**
 * @file task_mic.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz del medidor de nivel de ruido con micrófono electret (KY-038, salida AO) por ADC + DMA.
 * @details
 *  - TIM2 dispara el ADC1 a 10 kHz; el DMA llena un buffer circular y avisa por mitades.
 *  - Cada ventana (MIC_WIN muestras = 50 ms) se quita la continua, se calcula la potencia y se promedia en
 *    modo "rápido" (125 ms) y "lento" (1 s), como un sonómetro.
 *  - dB = 10*log10(potencia en cuentas^2) + MIC_CAL_OFFSET_DB. Sin calibrar son dB RELATIVOS; con
 *    Mic_Calibrate() contra un sonómetro de referencia quedan aproximadamente en dB SPL (sin ponderación
 *    A y con la respuesta propia del micrófono: valor educativo, no metrológico).
 *
 * @par Configuración en CubeMX (una sola vez)
 *  - ADC1: IN3 (pin PA3 = A0 del Nucleo). Resolution 12 bits, Scan OFF, Continuous OFF, External Trigger
 *    Source = Timer 2 Trigger Out event, Trigger Edge = Rising, Sampling time 84 cycles, DMA Continuous
 *    Requests = ENABLE.
 *  - ADC1 > DMA Settings: Add -> ADC1, modo Circular, Data Width Half Word, Increment Address solo Memory.
 *  - NVIC: habilitar DMA2 stream0 global interrupt (ADC1 usa DMA2 Stream 0).
 *  - TIM2: Clock Source Internal, Prescaler 89, Counter Period 99 (= 10 kHz con APB1 timer a 90 MHz),
 *    Trigger Event Selection (TRGO) = Update Event. No hace falta interrupción.
 *  - Alimentar el KY-038 con 3,3 V (no 5 V) para que AO quede dentro del rango del ADC.
 *
 * @version 1.0
 * @date 2026
 */
#ifndef TASK_MIC_H
#define TASK_MIC_H

#include <stdbool.h>
#include <stdint.h>
#include "main.h"

/**
 * @brief Habilita el medidor de ruido.
 * @details 1 = se compila todo el módulo (valor por defecto). 0 = no se compila, útil para construir el
 *          proyecto antes de configurar ADC1 y TIM2 en CubeMX.
 */
#ifndef MIC_ENABLE
#define MIC_ENABLE          1
#endif

/**
 * @name Parámetros del muestreo y de la validez de la señal
 * @{
 */
#define MIC_FS_HZ           10000U     /**< Frecuencia de muestreo, en Hz (la fija TIM2: PSC = 89, ARR = 99). */
#define MIC_WIN             500U       /**< Muestras por ventana: 50 ms. */
#define MIC_CAL_OFFSET_DB   30.0f      /**< Offset inicial en dB; se ajusta con Mic_Calibrate() o con la tecla 'k' de la consola. */
#define MIC_MEAN_MIN        50U        /**< Media mínima válida, en cuentas del ADC. */
#define MIC_MEAN_MAX        4045U      /**< Media máxima válida, en cuentas. Fuera de [MIN, MAX] = señal pegada a un extremo o desconectada. */
/** @} */

#if MIC_ENABLE
/**
 * @brief Arranca el muestreo con ADC y DMA.
 * @details Antes verifica que el ADC esté disparado por el timer, que el DMA sea circular de 16 bits y que
 *          el timer genere TRGO por actualización. Si algo no coincide con CubeMX lo explica por consola.
 * @param hadc ADC del micrófono (ADC1).
 * @param htim Timer que dispara el ADC (TIM2).
 * @return true si el muestreo arrancó; false si la configuración de CubeMX no coincide o falla el DMA
 *         (en ese caso se reporta E_INIT_PERIPH y se marca DEG_MIC).
 */
bool Mic_Init(ADC_HandleTypeDef *hadc, TIM_HandleTypeDef *htim);

/**
 * @brief Procesa las ventanas listas y actualiza noise_db y SENS_MIC en los datos compartidos.
 * @note Llamar en cada vuelta del super-loop. No hace nada si Mic_Init() falló.
 */
void Mic_Poll(void);

/**
 * @brief Avisa que el DMA llenó la primera mitad del buffer.
 * @param hadc ADC que generó la interrupción; se ignora si no es el del micrófono.
 * @note Llamar desde HAL_ADC_ConvHalfCpltCallback (ya conectado en bsp_callbacks.c). Corre en interrupción.
 */
void Mic_DmaHalfCplt(ADC_HandleTypeDef *hadc);

/**
 * @brief Avisa que el DMA llenó la segunda mitad del buffer.
 * @param hadc ADC que generó la interrupción; se ignora si no es el del micrófono.
 * @note Llamar desde HAL_ADC_ConvCpltCallback (ya conectado en bsp_callbacks.c). Corre en interrupción.
 */
void Mic_DmaCplt(ADC_HandleTypeDef *hadc);

/**
 * @brief Ajusta el offset para que el nivel actual (rápido) valga ref_db.
 * @param ref_db Nivel de referencia, en dB, medido con un sonómetro.
 * @return true si se ajustó; false si todavía no hay ninguna medida.
 */
bool  Mic_Calibrate(float ref_db);

/**
 * @brief Offset de calibración vigente.
 * @return Offset en dB.
 */
float Mic_GetOffset(void);

/** @brief Imprime por consola el estado del micrófono: media, rms, mínimo y máximo, dB, ventanas y overruns. */
void Mic_PrintStatus(void);
#endif /* MIC_ENABLE */

#endif /* TASK_MIC_H */
