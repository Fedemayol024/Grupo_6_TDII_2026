/**
 * @file task_ctrl.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de la tarea de CONTROL: elige la temperatura de control y calcula el duty del ventilador.
 * @details
 *  - Temperatura de control con cadena de respaldo: HTU21 -> BMP180, según valid_mask. El DS18B20 mide
 *    el líquido y no controla (salvo que se habilite CTRL_DS18B20_AS_BACKUP).
 *  - Sin ninguna temperatura válida: estado seguro (ventilador al 100 %) y error E_TEMP_ALL_INVALID.
 *  - Con temperatura: encendido con histéresis y velocidad proporcional.
 *      - Enciende cuando T >= consigna y apaga cuando T <= consigna - CTRL_HYST_C.
 *      - Encendido: duty = CTRL_DUTY_MIN en la consigna, subiendo linealmente hasta 100 % en
 *        consigna + CTRL_BAND_C.
 *
 *  Los parámetros se pueden redefinir con símbolos del proyecto (cada uno está bajo #ifndef).
 * @note La tarea solo escribe la temperatura de control, la fuente, la consigna y el duty en los datos
 *       compartidos; el ventilador se maneja a través del driver cooler_mosfet_STM32.
 * @version 1.0
 * @date 2026
 */
#ifndef TASK_CTRL_H
#define TASK_CTRL_H

#include <stdbool.h>
#include "shared_data.h"
#include <cooler_mosfet_STM32.h>

/**
 * @name Parámetros del control
 * @{
 */
#ifndef CTRL_SETPOINT_MIN_C
#define CTRL_SETPOINT_MIN_C   25.0f   /**< Límite inferior de la consigna, en °C. */
#endif
#ifndef CTRL_SETPOINT_MAX_C
#define CTRL_SETPOINT_MAX_C   60.0f   /**< Límite superior de la consigna, en °C. */
#endif
#ifndef CTRL_BAND_C
#define CTRL_BAND_C           10.0f   /**< Grados por encima de la consigna para llegar al 100 %. */
#endif
#ifndef CTRL_HYST_C
#define CTRL_HYST_C            1.0f   /**< El ventilador se apaga a consigna - histéresis, en °C. */
#endif
#ifndef CTRL_DUTY_MIN
#define CTRL_DUTY_MIN         20.0f   /**< Duty mínimo con el que el ventilador gira estable, en % (medir y ajustar). */
#endif
/** @} */

/**
 * @brief Asocia el ventilador al control.
 * @details Deja la histéresis en "encendido" y borra los contadores: hasta tener una lectura válida el
 *          ventilador permanece encendido (estado seguro).
 * @param fan Ventilador ya inicializado.
 */
void Ctrl_Init(Cooler_t *fan);

/**
 * @brief Elige la temperatura de control según la cadena de respaldo.
 * @param temp Recibe la temperatura elegida (0 si no hay ninguna). Puede ser NULL.
 * @param src  Recibe la fuente elegida (CTRL_SRC_NONE si no hay ninguna). Puede ser NULL.
 * @return true si hay alguna temperatura válida; false si ninguna (src = CTRL_SRC_NONE).
 */
bool Select_ControlTemp(float *temp, control_source_t *src);

/**
 * @brief Un ciclo de control.
 * @note Llamar una vez por segundo (estado CONTROL de la MEF) y solo con el ventilador en modo
 *       automático.
 */
void Task_Control(void);

/**
 * @brief Fija la consigna en grados.
 * @param celsius Consigna deseada; se limita a [CTRL_SETPOINT_MIN_C, CTRL_SETPOINT_MAX_C].
 * @return true si se guardó (aunque haya sido limitada); false si el valor es NaN.
 */
bool Ctrl_SetSetpoint(float celsius);

/**
 * @brief Nombre legible de la fuente de temperatura.
 * @param src Fuente de temperatura.
 * @return "DS18B20", "HTU21", "BMP180" o "ninguna".
 */
const char *Ctrl_SourceName(control_source_t src);

/**
 * @brief Habilita el DS18B20 como último respaldo del control.
 * @details 1 = el DS18B20 entra al final de la cadena. Por defecto 0, porque es la sonda del líquido y
 *          no la del aire.
 */
#ifndef CTRL_DS18B20_AS_BACKUP
#define CTRL_DS18B20_AS_BACKUP 0
#endif

#endif /* TASK_CTRL_H */
