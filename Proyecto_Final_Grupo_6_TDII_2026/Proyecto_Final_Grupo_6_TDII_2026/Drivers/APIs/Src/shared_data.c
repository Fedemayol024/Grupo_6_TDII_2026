/**
 * @file shared_data.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación de los datos compartidos: instancia única, inicialización y accesores.
 * @details Contiene la única instancia de SharedData_t, la inicializa con valores seguros y entrega punteros
 *          de lectura y de escritura. También traduce un bit SENS_xxx al nombre del sensor.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  La idea
 *  -------
 *  Las tareas del sistema (adquisicion, control, registro, comunicacion, pantalla) no se pasan
 *  datos entre si: todas leen y escriben una unica estructura, s_data. Asi, por ejemplo, la
 *  adquisicion guarda la temperatura y la pantalla, el CSV y el Bluetooth la leen de ahi.
 *
 *  Por que se devuelven punteros en vez de copias
 *  ----------------------------------------------
 *  Si una tarea copiara la estructura, modificara su copia y la volviera a guardar, podria pisar
 *  banderas que otro modulo escribio en el medio (por ejemplo error_flags). Con un puntero cada
 *  modulo toca solo el campo que le corresponde.
 *
 *  Reglas de uso
 *  -------------
 *    - Data_Get()  devuelve un puntero de solo lectura (const): para leer.
 *    - Data_Edit() devuelve un puntero de escritura: solo para las tareas del lazo principal.
 *    - Las interrupciones NO deben tocar esta estructura. Como todo corre en el lazo principal y
 *      una funcion termina antes de que empiece la siguiente, no hace falta ninguna proteccion
 *      contra accesos simultaneos.
 *
 *  Valores iniciales de seguridad
 *  ------------------------------
 *  Hasta que el control decida, el ventilador figura al 100 % y no hay fuente de temperatura.
 * ============================================================================
 */

#include "shared_data.h"
#include <string.h>

/* Consigna de temperatura al arrancar, en grados C (dentro del rango permitido de 25 a 60) */
#define DEFAULT_SETPOINT_C  35.0f

/* La unica instancia de los datos compartidos. Es estatica: solo se accede por las funciones de abajo */
static SharedData_t s_data;

/* ------------------------------------------------------------------------- */
/* Deja todo en cero y luego fija los valores iniciales que no son cero. Se llama una sola vez
 * (desde Bringup_HwInit); llamarla de nuevo borraria las medidas y las banderas de error. */
void Data_Init(void)
{
    memset(&s_data, 0, sizeof s_data);
    s_data.setpoint       = DEFAULT_SETPOINT_C;
    s_data.fan_duty       = 100.0f;            /* estado seguro hasta que el control decida */
    s_data.control_source = CTRL_SRC_NONE;
    s_data.mode           = MODE_NORMAL;
    /* Se copia un caracter menos que el tamano para que el ultimo siga en cero (fin de texto) */
    strncpy(s_data.reset_cause, "desconocida", sizeof s_data.reset_cause - 1U);
}

/* Accesores: devuelven la direccion de la instancia unica. La version Get es de solo lectura. */
const SharedData_t *Data_Get(void)  { return &s_data; }
SharedData_t       *Data_Edit(void) { return &s_data; }

/*
 * Traduce un bit SENS_xxx al nombre del sensor, para los mensajes de error (por ejemplo
 * "[ERR] SENS_TIMEOUT (no critica) origen=HTU21"). Espera un unico bit; si recibe 0 o una
 * combinacion devuelve "-".
 */
const char *Data_SensorName(uint32_t sens_bit)
{
    switch (sens_bit) {
    case SENS_DS18B20: return "DS18B20";
    case SENS_HTU21:   return "HTU21";
    case SENS_BMP180:  return "BMP180";
    case SENS_BH1750:  return "BH1750";
    case SENS_RTC:     return "RTC";
    case SENS_MIC:     return "MIC";
    default:           return "-";
    }
}
