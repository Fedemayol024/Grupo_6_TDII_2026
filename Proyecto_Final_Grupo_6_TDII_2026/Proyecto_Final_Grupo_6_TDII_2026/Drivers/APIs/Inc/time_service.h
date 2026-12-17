/**
 * @file time_service.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de la base de tiempos del super-loop, los timeouts sin bloqueo, la hora del sistema y la
 *        medición de tiempos con el contador de ciclos DWT.
 * @details Reúne cuatro servicios de tiempo:
 *  - Periodos de 200 ms (pantalla) y 1 s (ciclo de la máquina de estados), generados a partir de
 *    HAL_GetTick() sin interrupciones propias.
 *  - Timeouts sin bloqueo, seguros frente al desborde del contador de milisegundos.
 *  - Medición de tiempos cortos con el contador de ciclos del núcleo (DWT) y espera activa en
 *    microsegundos.
 *  - Hora del sistema, que la tarea de adquisición copia del DS3231, y su formato para texto y para FatFS.
 * @version 1.0
 * @date 2026
 */
#ifndef TIME_SERVICE_H
#define TIME_SERVICE_H

#include "main.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rtc_ds3231_STM32.h"

/**
 * @name Periodos de la base de tiempos
 * @{
 */
#define TIME_PERIOD_UI_MS     200U     /**< Periodo de refresco de la pantalla, en ms. */
#define TIME_PERIOD_CYCLE_MS  1000U    /**< Periodo del ciclo del sistema, en ms. */
/** @} */

/**
 * @brief Inicializa las referencias de tiempo y el contador DWT.
 * @note Llamar una vez al arrancar, antes de usar el resto del módulo.
 */
void Time_Init(void);

/**
 * @brief Actualiza las banderas de periodo.
 * @note Llamar en cada vuelta del super-loop. Genera las banderas de 200 ms y 1 s.
 */
void Time_Poll(void);

/**
 * @brief Consulta y consume la bandera del periodo de 200 ms.
 * @return true si hay un periodo pendiente (y lo consume).
 */
bool Time_Take200ms(void);

/**
 * @brief Consulta y consume la bandera del periodo de 1 s.
 * @return true si hay un periodo pendiente (y lo consume).
 */
bool Time_Take1s(void);

/**
 * @brief Cantidad de periodos de 200 ms que se atrasaron.
 * @return Cuenta de periodos que el lazo no atendió a tiempo.
 */
uint32_t Time_Overruns200ms(void);

/**
 * @brief Cantidad de periodos de 1 s que se atrasaron.
 * @return Cuenta de periodos que el lazo no atendió a tiempo.
 */
uint32_t Time_Overruns1s(void);

/**
 * @brief Timeout sin bloqueo, seguro frente al desborde de HAL_GetTick().
 * @param start      Instante de inicio, tomado con HAL_GetTick().
 * @param timeout_ms Duración del timeout, en ms.
 * @return true si ya pasaron al menos timeout_ms desde start.
 */
static inline bool Tick_Elapsed(uint32_t start, uint32_t timeout_ms)
{
    return (uint32_t)(HAL_GetTick() - start) >= timeout_ms;
}

/**
 * @brief Contador de ciclos del núcleo, para medir pasos.
 * @return Valor actual del contador DWT (32 bits, da la vuelta cada ~23,8 s a 180 MHz).
 */
static inline uint32_t Time_Cycles(void) { return DWT->CYCCNT; }

/**
 * @brief Convierte ciclos del núcleo a microsegundos.
 * @param cycles Cantidad de ciclos.
 * @return Tiempo equivalente en µs, según SystemCoreClock.
 */
uint32_t Time_CyclesToUs(uint32_t cycles);

/**
 * @brief Espera activa en microsegundos.
 * @param us Tiempo a esperar, en µs.
 * @note Usa DWT y requiere Time_Init(). Solo para esperas muy cortas: bloquea la CPU.
 */
void Time_DelayUs(uint32_t us);

/**
 * @brief Actualiza la hora actual del sistema.
 * @param t     Hora leída del DS3231 (puede ser NULL si valid es false).
 * @param valid true si la hora es confiable; false la marca como no válida.
 * @note La actualiza la tarea de adquisición desde el DS3231.
 */
void Time_SetNow(const DS3231_Time *t, bool valid);

/**
 * @brief Indica si la hora del sistema es válida.
 * @return true si hay una hora confiable.
 */
bool Time_IsValid(void);

/**
 * @brief Escribe la hora en texto.
 * @param buf Destino.
 * @param len Tamaño de buf, en bytes.
 * @details Con hora válida escribe "2026-11-18 02:16:07"; si no, el tiempo desde el arranque como
 *          "T+123.456" (segundos y milisegundos).
 */
void Time_Format(char *buf, size_t len);

/**
 * @brief Fecha y hora en formato FAT, para get_fattime() de FatFS.
 * @return Valor FAT de 32 bits. Sin hora válida devuelve 2026-01-01 00:00:00.
 */
uint32_t Time_GetFatTime(void);

#endif /* TIME_SERVICE_H */
