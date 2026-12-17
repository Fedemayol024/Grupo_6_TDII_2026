/**
 * @file uart_STM32.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Cabecera del driver UART genérico 100% no bloqueante (RX/TX por Ring Buffers e Interrupciones).
 * @details Uso típico:
 *          1. UART_Driver_Init(&huart2);
 *          2. UART_Driver_StartReceive_IT();
 *          3. Redirigir los callbacks de la HAL a los handlers del driver:
 *
 * @code
 * void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart) { UART_Driver_RxHandler(huart); }
 * void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart) { UART_Driver_TxHandler(huart); }
 * void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)  { UART_Driver_ErrorHandler(huart); }
 * @endcode
 *
 *          4. Llamar periódicamente a UART_Driver_Process() desde el bucle principal.
 * @version 1.4
 * @date 2026
 */

#ifndef UART_STM32_H
#define UART_STM32_H

/* Los headers de la HAL se incluyen FUERA del bloque extern "C" */
#include "main.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Inicializa el driver UART, los buffers circulares y engancha la instancia HAL.
 * @note  Debe llamarse antes que cualquier otra función del driver.
 * @param huart Puntero a la estructura de control UART de la HAL.
 */
void UART_Driver_Init(UART_HandleTypeDef *huart);

/**
 * @brief Encola un único carácter para transmitir (no bloqueante).
 * @param c Carácter a transmitir.
 * @return 1 si el carácter fue encolado, 0 si fue descartado (buffer TX lleno o driver sin inicializar).
 */
uint8_t UART_Driver_SendChar(char c);

/**
 * @brief Encola una cadena terminada en nulo para transmitir (no bloqueante).
 * @note  Si el buffer TX se llena, se detiene en el primer carácter que no entra.
 * @param str Puntero al string a transmitir.
 * @return Cantidad de caracteres efectivamente encolados.
 */
uint16_t UART_Driver_SendString(const char *str);

/**
 * @brief Inicia la escucha asíncrona por interrupción para recepción.
 * @note  Debe llamarse después de UART_Driver_Init().
 */
void UART_Driver_StartReceive_IT(void);

/**
 * @brief Verifica si hay datos disponibles en el buffer RX.
 * @return 1 si hay al menos un byte para leer, 0 si el buffer está vacío.
 */
uint8_t UART_Driver_DataAvailable(void);

/**
 * @brief Lee el siguiente byte del buffer RX (FIFO).
 * @param pData Puntero donde se guarda el byte leído.
 * @return 1 si se leyó un byte, 0 si no había datos o pData es NULL.
 */
uint8_t UART_Driver_ReadChar(uint8_t *pData);

/**
 * @brief Tarea de mantenimiento: reintenta re-armar RX si falló y destraba TX si quedó colgado.
 * @note  Llamar periódicamente desde el bucle principal (barata si no hay nada que hacer).
 */
void UART_Driver_Process(void);

/**
 * @brief Cantidad de bytes recibidos que se perdieron por buffer RX lleno.
 */
uint32_t UART_Driver_GetRxOverflowCount(void);

/**
 * @brief Cantidad de bytes a transmitir que se descartaron por buffer TX lleno.
 */
uint32_t UART_Driver_GetTxOverflowCount(void);

/**
 * @brief Cantidad de veces que HAL_UART_Receive_IT devolvió error al re-armar la recepción.
 */
uint32_t UART_Driver_GetRxRearmFailCount(void);

/**
 * @brief Manejador de recepción. Llamar desde HAL_UART_RxCpltCallback().
 * @param huart Instancia que disparó el callback (se ignora si no es la del driver).
 */
void UART_Driver_RxHandler(UART_HandleTypeDef *huart);

/**
 * @brief Manejador de transmisión completada. Llamar desde HAL_UART_TxCpltCallback().
 * @param huart Instancia que disparó el callback (se ignora si no es la del driver).
 */
void UART_Driver_TxHandler(UART_HandleTypeDef *huart);

/**
 * @brief Manejador de errores. Llamar desde HAL_UART_ErrorCallback().
 * @param huart Instancia que disparó el callback (se ignora si no es la del driver).
 */
void UART_Driver_ErrorHandler(UART_HandleTypeDef *huart);

#ifdef __cplusplus
}
#endif

#endif /* UART_STM32_H */
