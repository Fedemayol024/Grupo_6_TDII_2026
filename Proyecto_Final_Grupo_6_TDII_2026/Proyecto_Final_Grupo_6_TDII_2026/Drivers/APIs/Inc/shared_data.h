/**
 * @file shared_data.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de los datos compartidos entre tareas: estructura única, máscaras de validez y de degradación.
 * @details Define la estructura que concentra las medidas, la hora, el estado del control del ventilador y el
 *          estado del sistema (modo, funciones omitidas, fallas y causa del reset), y las funciones para
 *          acceder a ella. La adquisición la escribe y el resto de las tareas la lee.
 * @note Todo corre en el super-loop: no hay accesos concurrentes y las ISR no tocan esta estructura.
 *       Data_Get() devuelve un puntero de solo lectura y Data_Edit() uno de escritura. Se evita
 *       copiar la estructura para no pisar flags que otro módulo escribió mientras tanto.
 * @version 1.0
 * @date 2026
 */
#ifndef SHARED_DATA_H
#define SHARED_DATA_H

#include <stdbool.h>
#include <stdint.h>
#include "rtc_ds3231_STM32.h"

/**
 * @name Bits de valid_mask
 * @brief Un bit por sensor: 1 = el último dato de ese sensor es válido.
 * @{
 */
#define SENS_DS18B20   (1UL << 0)   /**< Temperatura 1-Wire del DS18B20. */
#define SENS_HTU21     (1UL << 1)   /**< Temperatura y humedad del HTU21. */
#define SENS_BMP180    (1UL << 2)   /**< Temperatura y presión del BMP180. */
#define SENS_BH1750    (1UL << 3)   /**< Luminosidad del BH1750. */
#define SENS_RTC       (1UL << 4)   /**< Hora del DS3231. */
#define SENS_MIC       (1UL << 5)   /**< Nivel de ruido del micrófono. */
/** @} */

/**
 * @name Bits de degraded_mask
 * @brief Un bit por función omitida: 1 = esa función está fuera de servicio y el sistema sigue sin ella.
 * @note DEG_ETH y DEG_TFT están reservados: hoy ningún módulo los activa.
 * @{
 */
#define DEG_SD         (1UL << 0)   /**< Sin registro en la tarjeta SD. */
#define DEG_BT         (1UL << 1)   /**< Sin Bluetooth. */
#define DEG_ETH        (1UL << 2)   /**< Sin Ethernet/MQTT (reservado). */
#define DEG_TFT        (1UL << 3)   /**< Sin pantalla (reservado). */
#define DEG_RTC        (1UL << 4)   /**< Sin hora confiable del RTC. */
#define DEG_MIC        (1UL << 5)   /**< Sin medición de ruido. */
/** @} */

/** @brief Cantidad de posiciones de la tabla de reintentos por causa (debe ser al menos E_COUNT). */
#define DATA_RETRY_SLOTS  24U

/** @brief Origen de la temperatura que usa el control del ventilador. */
typedef enum {
    CTRL_SRC_NONE = 0,      /**< Ninguna temperatura válida. */
    CTRL_SRC_DS18B20,       /**< DS18B20 (solo si se habilita como último recurso). */
    CTRL_SRC_HTU21,         /**< HTU21 (primera opción). */
    CTRL_SRC_BMP180         /**< BMP180 (respaldo del HTU21). */
} control_source_t;

/** @brief Modo de funcionamiento del sistema. */
typedef enum {
    MODE_NORMAL = 0,        /**< Todas las funciones en servicio. */
    MODE_DEGRADED           /**< Alguna función fue omitida (ver degraded_mask). */
} system_mode_t;

/**
 * @brief Estructura única de datos compartidos.
 * @details Hay una sola instancia, que se obtiene con Data_Get() o Data_Edit(). La adquisición escribe las
 *          medidas y el resto de las tareas las lee.
 */
typedef struct {
    /* Medidas */
    float temp_ds18b20;          /**< Temperatura del DS18B20, en °C. */
    float temp_htu21;            /**< Temperatura del HTU21, en °C. */
    float temp_bmp180;           /**< Temperatura del BMP180, en °C. */
    float humidity;              /**< Humedad relativa, en %. */
    float pressure;              /**< Presión atmosférica, en hPa. */
    float lux;                   /**< Luminosidad, en lux. */
    float noise_db;              /**< Nivel de ruido del micrófono, en dB (relativos si no está calibrado). */

    /* Hora */
    DS3231_Time timestamp;       /**< Fecha y hora de la medición. */
    bool        time_valid;      /**< true si proviene del RTC y es confiable. */

    uint32_t valid_mask;         /**< Bits SENS_xxx: 1 = dato válido. */

    /* Control */
    float            control_temp;   /**< Temperatura que usa el control, en °C. */
    control_source_t control_source; /**< Sensor del que proviene control_temp. */
    float            setpoint;       /**< Consigna de temperatura, en °C. */
    float            fan_duty;       /**< Duty del ventilador, en % encendido. */

    /* Estado */
    system_mode_t mode;          /**< Modo normal o degradado. */
    uint32_t      degraded_mask; /**< Bits DEG_xxx: 1 = función omitida. */
    uint32_t      error_flags;   /**< Un bit por ErrorCode_t con las fallas reportadas. */
    uint8_t       last_error;    /**< Código ErrorCode_t de la última falla reportada. */
    uint8_t       retry_count[DATA_RETRY_SLOTS]; /**< Reintentos por causa (reservado: hoy la MEF lleva su propia cuenta). */
    char          reset_cause[16];               /**< Causa del último reset, en texto. */
} SharedData_t;

/**
 * @brief Pone todos los datos en su valor inicial.
 * @details Borra la estructura y fija la consigna en 35 °C, el duty en 100 % (estado seguro hasta que el
 *          control decida), sin fuente de control, modo normal y causa de reset "desconocida".
 * @note Llamar una sola vez al arrancar. Una segunda llamada borraría todo el estado.
 */
void                Data_Init(void);

/**
 * @brief Obtiene acceso de solo lectura a los datos.
 * @return Puntero constante a la estructura compartida.
 */
const SharedData_t *Data_Get(void);

/**
 * @brief Obtiene acceso de escritura a los datos.
 * @return Puntero a la estructura compartida.
 * @note Usar solo desde las tareas del super-loop, nunca desde una interrupción.
 */
SharedData_t       *Data_Edit(void);

/**
 * @brief Devuelve el nombre legible de un bit SENS_xxx.
 * @param sens_bit Un único bit SENS_xxx (por ejemplo SENS_HTU21).
 * @return Nombre del sensor (por ejemplo "HTU21"), o "-" si el valor no corresponde a un solo sensor.
 */
const char *Data_SensorName(uint32_t sens_bit);

#endif /* SHARED_DATA_H */
