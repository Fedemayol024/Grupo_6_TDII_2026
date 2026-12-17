/**
 * @file task_bt.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz del enlace Bluetooth (HC-05) con la app de PC o celular, sobre el driver bt_STM32.
 * @details
 *  - Salida: la misma línea CSV que se guarda en la SD, una vez por segundo, y el encabezado al
 *    conectarse. Las líneas de datos empiezan con un dígito.
 *  - Entrada: comandos de una línea terminados en CR y/o LF, sin distinguir mayúsculas:
 *
 *        PING                      -> "OK PONG"
 *        GET                       -> "OK <hora> tc=.. fuente=.. sp=.. fan=.. modo=.. ruido=.."
 *        SP=<grados>               -> consigna (se limita a CTRL_SETPOINT_MIN_C..MAX_C)
 *        FAN=AUTO | FAN=<0..100>   -> control automático o duty manual
 *        TIME=aaaa-mm-dd hh:mm:ss  -> pone en hora el DS3231
 *
 *    Toda respuesta empieza con "OK" o "ERR" (nunca con un dígito), así la app distingue una respuesta
 *    de una línea de datos.
 *  - La transmisión del driver es BLOQUEANTE: cada registro (~140 bytes) bloquea el lazo ~140 ms a
 *    9600 baudios, ~36 ms a 38400 y ~12 ms a 115200. Conviene configurar el HC-05 a 115200
 *    (AT+UART=115200,0,0) y la USART igual.
 *  - Sin pin STATE el driver cree que siempre hay enlace. Para no transmitir al vacío, en ese caso se
 *    considera enlace activo solo si llegó algún byte en los últimos BT_RX_LINK_TIMEOUT_MS (la app debe
 *    mandar PING o GET cada pocos segundos).
 *
 * @par Configuración en CubeMX
 *  USART6 (PG9 RX, PG14 TX), Asynchronous, baudios del módulo, 8N1, interrupción global de USART6.
 *  Opcional: un pin de entrada con la etiqueta BT_STATE (sin pull) conectado al pin STATE del HC-05.
 *
 * @par Cableado
 *  HC-05 VCC a 5 V, GND común, TXD del HC-05 a PG9 y RXD del HC-05 a PG14.
 *
 * @version 1.0
 * @date 2026
 */
#ifndef TASK_BT_H
#define TASK_BT_H

#include <stdbool.h>
#include <stdint.h>
#include "main.h"

/**
 * @brief Habilita el Bluetooth.
 * @details 1 = se compila todo el módulo (valor por defecto). 0 = no se compila nada, útil para construir
 *          el proyecto antes de configurar USART6 en CubeMX.
 */
#ifndef BT_ENABLE
#define BT_ENABLE               1
#endif

/**
 * @name Parámetros del enlace
 * @{
 */
#define BT_TX_TIMEOUT_MS        300U     /**< Timeout de HAL_UART_Transmit por envío, en ms. */
#define BT_LINE_MAX             64U      /**< Largo máximo de un comando recibido, en bytes. */
#define BT_STATE_DEBOUNCE_MS    300U     /**< Tiempo que STATE debe estar en alto para dar enlace, en ms. */
#define BT_RX_LINK_TIMEOUT_MS   15000U   /**< Sin pin STATE: hay enlace si llegó un byte hace menos que esto, en ms. */
/** @} */

#if BT_ENABLE
/**
 * @brief Arranca el driver Bluetooth sobre la UART indicada.
 * @param huart UART conectada al HC-05 (USART6).
 * @return true si quedó listo; false si falla, y en ese caso se marca DEG_BT y se reporta E_INIT_PERIPH.
 */
bool Bt_Init(UART_HandleTypeDef *huart);

/**
 * @brief Atiende la recepción: rearma el driver, lee los bytes llegados y ejecuta los comandos completos.
 * @note Llamar en cada vuelta del super-loop. Procesa hasta 64 bytes por llamada para no acaparar el lazo.
 */
void Bt_Poll(void);

/**
 * @brief Envía una línea por Bluetooth solo si hay enlace.
 * @param line Texto a enviar, con su CR/LF incluido.
 * @note Bloqueante mientras transmite (ver el tiempo según los baudios en la descripción del archivo).
 */
void Bt_Send(const char *line);

/**
 * @brief Avisa si se estableció un enlace nuevo.
 * @return true una sola vez por cada enlace nuevo (sirve para mandar el encabezado del CSV).
 */
bool Bt_TakeNewConnection(void);

/**
 * @brief Indica si hay un enlace activo.
 * @return true si el módulo está listo y hay enlace.
 */
bool Bt_IsLinked(void);

/** @brief Imprime por consola el estado del enlace: comandos, tiempos de envío y bytes perdidos. */
void Bt_PrintStatus(void);

/**
 * @brief Rutina de recepción de la UART del módulo.
 * @param huart UART que generó la interrupción; se ignora si no es la del Bluetooth.
 * @note Se llama desde HAL_UART_RxCpltCallback (ya conectada en bsp_callbacks.c). Corre en interrupción.
 */
void Bt_RxCallback(UART_HandleTypeDef *huart);

/**
 * @brief Rutina de error de la UART del módulo.
 * @param huart UART que generó el error; se ignora si no es la del Bluetooth.
 * @note Se llama desde HAL_UART_ErrorCallback (ya conectada en bsp_callbacks.c). Corre en interrupción.
 */
void Bt_ErrorCallback(UART_HandleTypeDef *huart);
#endif /* BT_ENABLE */

#endif /* TASK_BT_H */
