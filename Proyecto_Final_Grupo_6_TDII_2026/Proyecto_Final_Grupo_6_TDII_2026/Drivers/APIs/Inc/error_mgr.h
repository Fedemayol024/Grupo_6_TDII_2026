/**
 * @file error_mgr.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz del gestor de errores: códigos de falla, severidades y funciones de registro y consulta.
 * @details Define la tabla de fallas del sistema (tabla 3.2 del diseño) y las funciones para registrarlas
 *          desde cualquier tarea y para que la máquina de estados las consulte al cierre de cada ciclo.
 *          El gestor solo registra y cuenta; la decisión de reintentar, degradar o reiniciar la toma la MEF.
 * @version 1.0
 * @date 2026
 */
#ifndef ERROR_MGR_H
#define ERROR_MGR_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Códigos de falla del sistema.
 * @details Cada código ocupa un bit en la máscara de fallas (1 << código), por eso no puede haber más de 32.
 *          E_COUNT no es una falla: es la cantidad de códigos y sirve para dimensionar tablas y recorrer la lista.
 */
typedef enum {
    E_NONE = 0,         /**< Sin falla (no se reporta nunca). */
    E_INIT_PERIPH,      /**< Un periférico no respondió al inicializarse. */
    E_I2C_BUS,          /**< Bus I2C ocupado o con SDA colgada. */
    E_SENS_TIMEOUT,     /**< Un sensor no respondió a tiempo. */
    E_SENS_RANGE,       /**< Un sensor entregó un valor fuera de su rango físico. */
    E_SENS_CRC,         /**< Un sensor entregó un dato con CRC incorrecto. */
    E_TEMP_ALL_INVALID, /**< Ninguna temperatura es válida: el ventilador queda al 100 %. */
    E_RTC_INVALID,      /**< El DS3231 no responde o la hora no es confiable. */
    E_MIC,              /**< Falla del micrófono o de su DMA. */
    E_SD_MOUNT,         /**< No se pudo montar la tarjeta SD. */
    E_SD_WRITE,         /**< Falló una escritura en la tarjeta SD. */
    E_BT_TIMEOUT,       /**< Falló o venció un envío por Bluetooth. */
    E_ETH,              /**< Falla de Ethernet o MQTT (opcional). */
    E_TFT,              /**< Falla de la pantalla TFT. */
    E_PWM_FAULT,        /**< El PWM del ventilador falló o se detuvo (crítica). */
    E_HARDFAULT,        /**< Excepción del procesador (crítica). */
    E_CLOCK,            /**< Falla del reloj del sistema (crítica). */
    E_WDT_RESET,        /**< El arranque fue causado por el watchdog (informativa). */
    E_TIMEOUT_STEP,     /**< Una etapa del ciclo superó su presupuesto de tiempo (informativa). */
    E_COUNT             /**< Cantidad de códigos (no es una falla). */
} ErrorCode_t;

/**
 * @brief Severidades con que se reporta una falla.
 * @note La severidad se usa para informar por consola y para saber la peor falla del ciclo. La decisión de
 *       qué hacer con cada falla la toma la MEF según el código, no según la severidad.
 */
typedef enum {
    SEV_INFO = 0,       /**< Informativa: solo se registra. */
    SEV_NONCRITICAL,    /**< No crítica: el dato queda inválido y el sistema sigue. */
    SEV_RETRY,          /**< Reintentable: se intenta recuperar. */
    SEV_CRITICAL        /**< Crítica: requiere estado seguro y reinicio. */
} ErrorSev_t;

/**
 * @brief Registra una falla.
 * @details Cuenta la falla, la anota en la máscara del ciclo en curso, activa su bit en las banderas de los datos
 *          compartidos (error_flags), guarda el código como último error y avisa por consola. Para no
 *          inundar la consola, solo imprime la primera vez y luego una de cada 60.
 * @param code   Código de la falla. Si es E_NONE o no es válido, se ignora.
 * @param sev    Severidad. Un valor mayor que SEV_CRITICAL se toma como SEV_CRITICAL.
 * @param origin Bit SENS_xxx del sensor que la originó, o 0 si no corresponde a un sensor.
 */
void Error_Report(ErrorCode_t code, ErrorSev_t sev, uint32_t origin);

/**
 * @brief Indica si hubo fallas nuevas desde la última consulta.
 * @details Consume la indicación: una segunda llamada seguida devuelve false.
 * @return true si se reportó alguna falla desde la llamada anterior.
 */
bool Error_HadNew(void);

/**
 * @brief Devuelve y limpia las fallas reportadas desde la última llamada.
 * @details La usa la MEF en el estado INIT y en el cierre de cada ciclo.
 * @param[out] sev_max Si no es NULL, recibe la mayor severidad vista (SEV_INFO si no hubo nada).
 * @return Máscara de fallas, con un bit (1 << ErrorCode_t) por cada código reportado.
 */
uint32_t Error_TakeCycle(ErrorSev_t *sev_max);

/**
 * @brief Indica si alguna vez se reportó una falla crítica.
 * @return true si se reportó alguna falla crítica desde el arranque.
 * @note No se borra: queda activa hasta el próximo reinicio.
 */
bool Error_CriticalPending(void);

/**
 * @brief Devuelve cuántas veces se reportó una falla.
 * @param code Código de la falla.
 * @return Cantidad de reportes desde el arranque; 0 si el código no es válido.
 */
uint32_t    Error_Count(ErrorCode_t code);

/**
 * @brief Borra las banderas de falla de los datos compartidos.
 * @note No modifica los contadores ni el último error.
 */
void        Error_ClearFlags(void);

/**
 * @brief Devuelve el nombre de una falla.
 * @param code Código de la falla.
 * @return Texto con el nombre (por ejemplo "SD_WRITE"), o "?" si el código no es válido.
 */
const char *Error_Name(ErrorCode_t code);

#endif /* ERROR_MGR_H */
