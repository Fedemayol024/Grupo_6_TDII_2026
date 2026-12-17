/**
 * @file bus_i2c.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de recuperación del bus I2C compartido por los sensores.
 * @details Declara la función que libera el bus cuando un esclavo queda reteniendo la línea SDA en bajo
 *          (por ejemplo, tras un reset del micro en medio de una transacción) y una función para leer el
 *          nivel de las dos líneas. También define los pines físicos que usa el I2C.
 * @version 1.0
 * @date 2026
 */
#ifndef BUS_I2C_H
#define BUS_I2C_H

#include "main.h"
#include <stdbool.h>

/**
 * @name Pines físicos del I2C
 * @brief Pines de SCL y SDA que usa el bus de los sensores (I2C1).
 * @note Deben coincidir con los que configura CubeMX en HAL_I2C_MspInit() (hal_msp.c). Para usar otros
 *       pines basta con definir estas cuatro macros antes de incluir este archivo.
 * @{
 */
#ifndef I2C_SCL_PORT
#define I2C_SCL_PORT  GPIOB          /**< Puerto de la línea SCL. */
#define I2C_SCL_PIN   GPIO_PIN_8     /**< Pin de la línea SCL (PB8). */
#define I2C_SDA_PORT  GPIOB          /**< Puerto de la línea SDA. */
#define I2C_SDA_PIN   GPIO_PIN_9     /**< Pin de la línea SDA (PB9). */
#endif
/** @} */

/**
 * @brief Recupera el bus I2C cuando SDA queda colgada.
 * @details Desinicializa el I2C, entrega hasta 9 pulsos de SCL en modo GPIO hasta que SDA se libere,
 *          genera una condición de STOP y vuelve a inicializar el periférico.
 * @param hi2c Manejador del I2C a recuperar (por ejemplo, &hi2c1).
 * @return true si SDA quedó liberada y el I2C se reinicializó bien; false en caso contrario.
 * @note Requiere Time_Init() previo, porque usa Time_DelayUs(). Los drivers con máquina de estados
 *       (HTU21, BMP180) deben re-inicializarse después de la recuperación.
 */
bool I2C_BusRecover(I2C_HandleTypeDef *hi2c);

/**
 * @brief Lee el nivel actual de las líneas SCL y SDA.
 * @details En reposo, con el bus libre, ambas deben estar en alto por los pull-up. Una línea en bajo
 *          indica un bus ocupado o colgado.
 * @param scl_high Recibe true si SCL está en alto. Puede ser NULL si no interesa.
 * @param sda_high Recibe true si SDA está en alto. Puede ser NULL si no interesa.
 */
void I2C_ReadLines(bool *scl_high, bool *sda_high);

#endif /* BUS_I2C_H */
