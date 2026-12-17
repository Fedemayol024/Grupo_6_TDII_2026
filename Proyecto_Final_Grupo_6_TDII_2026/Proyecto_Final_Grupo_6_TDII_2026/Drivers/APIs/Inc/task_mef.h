/**
 * @file task_mef.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de la máquina de estados del sistema (sección 3 del diseño) y planificador cooperativo.
 * @details Secuencia de estados:
 * @verbatim
   RESET -> INIT -> IDLE -> ADQUISICION -> CONTROL -> REGISTRO -> COMUNICACION -> CIERRE DE CICLO -> IDLE
                      ^                                                              |
                      +---------------------------- ERROR <--- (errores nuevos) -----+
 * @endverbatim
 *          Se ejecuta una etapa por llamada a MEF_Update(). En cada vuelta del super-loop, además, se
 *          atienden los servicios (consola, sensores, pantalla, micrófono, Bluetooth) y se refresca el
 *          IWDG.
 * @note El enum mef_state_t y la tabla de nombres de task_mef.c deben mantener el mismo orden.
 * @version 1.0
 * @date 2026
 */
#ifndef TASK_MEF_H
#define TASK_MEF_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Estados de la máquina. */
typedef enum {
    MEF_RESET = 0,      /**< Estado inicial; pasa a INIT. */
    MEF_INIT,           /**< Inicializa el hardware e inicia el IWDG. */
    MEF_IDLE,           /**< Espera el próximo segundo. */
    MEF_ACQ,            /**< Adquisición de sensores. */
    MEF_CONTROL,        /**< Control del ventilador. */
    MEF_LOG,            /**< Registro en la SD. */
    MEF_COMM,           /**< Comunicación (consola y Bluetooth). */
    MEF_CYCLE_END,      /**< Cierre de ciclo: revisa los errores nuevos. */
    MEF_ERROR,          /**< Clasifica y trata los errores. */
    MEF_STATE_COUNT     /**< Cantidad de estados (no es un estado). */
} mef_state_t;

/**
 * @name Presupuesto de tiempo por etapa
 * @brief Si una etapa lo supera se registra E_TIMEOUT_STEP, que es solo informativo.
 * @{
 */
#ifndef MEF_BUDGET_ACQ_US
#define MEF_BUDGET_ACQ_US      100000U   /**< Adquisición, en µs. */
#endif
#ifndef MEF_BUDGET_CONTROL_US
#define MEF_BUDGET_CONTROL_US    5000U   /**< Control, en µs. */
#endif
#ifndef MEF_BUDGET_LOG_US
#define MEF_BUDGET_LOG_US      250000U   /**< Registro en la SD, en µs. */
#endif
#ifndef MEF_BUDGET_COMM_US
#define MEF_BUDGET_COMM_US      50000U   /**< Comunicación, en µs. */
#endif
/** @} */

/** @brief Reintentos de una misma causa antes de pasar a modo degradado (o RESET si es esencial). */
#ifndef MEF_RETRY_MAX
#define MEF_RETRY_MAX 3U
#endif

/** @brief 1 = imprime cada transición de estado (solo para depurar). */
#ifndef MEF_TRACE
#define MEF_TRACE 0
#endif

/**
 * @brief Deja la máquina en el estado RESET.
 * @note Llamar una vez, antes del while(1).
 */
void        MEF_Init(void);

/**
 * @brief Ejecuta una etapa de la máquina y atiende los servicios.
 * @note Llamar en cada vuelta del while(1).
 */
void        MEF_Update(void);

/**
 * @brief Estado actual de la máquina.
 * @return Estado actual.
 */
mef_state_t MEF_GetState(void);

/**
 * @brief Nombre legible de un estado.
 * @param s Estado.
 * @return Nombre del estado, o "?" si el valor no corresponde a un estado.
 */
const char *MEF_StateName(mef_state_t s);

#endif /* TASK_MEF_H */
