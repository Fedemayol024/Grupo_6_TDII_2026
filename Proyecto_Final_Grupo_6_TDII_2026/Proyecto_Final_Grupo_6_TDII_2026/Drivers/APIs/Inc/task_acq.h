/**
 * @file task_acq.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de la tarea de ADQUISICIÓN: RTC DS3231, HTU21, BMP180, BH1750 y, opcionalmente, DS18B20.
 * @details La tarea tiene dos partes:
 *          - Acq_Poll(): se llama en cada vuelta del super-loop y avanza las máquinas de estado de los
 *            drivers no bloqueantes (HTU2x y BMP180).
 *          - Task_Acquire(): se llama una vez por segundo desde el estado ADQUISICIÓN de la MEF. Toma el
 *            resultado de la medición anterior, lo valida, actualiza los datos compartidos y dispara la
 *            medición siguiente (dos fases, sin esperas).
 *
 *          Los errores nunca detienen el ciclo: se registran con Error_Report() y el sensor pasa a
 *          "no válido" tras ACQ_FAIL_LIMIT ciclos seguidos sin dato.
 * @note Es la única tarea que escribe las medidas en SharedData_t.
 * @version 1.0
 * @date 2026
 */
#ifndef TASK_ACQ_H
#define TASK_ACQ_H

#include "main.h"
#include <stdbool.h>
#include "rtc_ds3231_STM32.h"

/**
 * @brief Habilita el soporte del DS18B20 (1-Wire).
 * @details 0 = no se compila nada del DS18B20 (valor por defecto). 1 = se compila; requiere un timer
 *          configurado en CubeMX con tick de 1 µs. Cambia también la estructura AcqConfig_t.
 * @note Si se cambia este valor, hay que cambiarlo igual en todos los archivos que lo usan (por ejemplo
 *       bringup.c), de lo contrario la configuración que se pasa a Acq_Init() no coincide.
 */
#ifndef ACQ_USE_DS18B20
#define ACQ_USE_DS18B20 0
#endif

/** @brief Recursos de hardware que necesita la adquisición. Se completa en bringup.c y se pasa a Acq_Init(). */
typedef struct {
    I2C_HandleTypeDef *hi2c;            /**< Bus I2C de los sensores y del DS3231. */
#if ACQ_USE_DS18B20
    TIM_HandleTypeDef *htim_1wire;      /**< Timer con tick de 1 µs para los tiempos del 1-Wire. */
    GPIO_TypeDef      *ow_port;         /**< Puerto del pin de datos 1-Wire. */
    uint16_t           ow_pin;          /**< Pin de datos 1-Wire. */
#endif
} AcqConfig_t;

/**
 * @brief Inicializa cada dispositivo de la adquisición.
 * @details Revisa el estado del bus I2C (recupera el bus si SCL o SDA están en bajo) e inicializa RTC,
 *          HTU21, BMP180, BH1750 y, si está habilitado, DS18B20. Un dispositivo que no responde queda
 *          degradado y se reintenta más tarde.
 * @param cfg Recursos de hardware (no puede ser NULL).
 */
void Acq_Init(const AcqConfig_t *cfg);

/**
 * @brief Avanza las máquinas de estado de los drivers no bloqueantes.
 * @note Llamar en CADA vuelta del super-loop. No bloquea.
 */
void Acq_Poll(void);

/**
 * @brief Paso ADQUISICIÓN: evalúa las mediciones, actualiza los datos compartidos y dispara las siguientes.
 * @note Llamar una vez por segundo (la MEF lo hace en el estado ADQUISICIÓN).
 */
void Task_Acquire(void);

/**
 * @brief Ajusta la hora del DS3231 y actualiza la hora del sistema.
 * @details Escribe la hora y comprueba la bandera de oscilador detenido (OSF); si la hora quedó
 *          confiable, la marca como válida.
 * @param t Fecha y hora a escribir.
 * @return true si la hora quedó confiable; false si falló la escritura o el RTC sigue marcando OSF.
 * @note La usan el arranque (hora de compilación), el menú de la pantalla y el comando TIME= del protocolo.
 */
bool Acq_RtcSet(const DS3231_Time *t);

#endif /* TASK_ACQ_H */
