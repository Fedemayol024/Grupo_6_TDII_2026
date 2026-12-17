/**
 * @file task_ctrl.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación de la tarea de CONTROL: elección de la temperatura y cálculo del duty del ventilador.
 * @details Cada segundo toma la temperatura del aire (HTU21 y, de respaldo, BMP180), la compara con la
 *          consigna con histéresis y fija la velocidad del ventilador de forma proporcional. Sin
 *          temperatura válida lleva el ventilador al estado seguro (100 %).
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Que hace en un ciclo (Task_Control, una vez por segundo)
 *  --------------------------------------------------------
 *    1. Mantiene la consigna dentro de rango (25..60 C).
 *    2. Elige la temperatura de control: HTU21; si no es valida, BMP180. El DS18B20 mide el liquido,
 *       no el aire, y solo entra como ultimo recurso si CTRL_DS18B20_AS_BACKUP vale 1.
 *    3. Si no hay ninguna temperatura valida: estado seguro (ventilador al 100 %).
 *    4. Si hay temperatura: aplica la histeresis y calcula el duty.
 *
 *  Histeresis (evita que el ventilador prenda y apague a cada rato)
 *  ----------------------------------------------------------------
 *      t >= consigna                    -> el ventilador se enciende
 *      t <= consigna - CTRL_HYST_C      -> el ventilador se apaga
 *      entre las dos                    -> se mantiene como estaba
 *
 *  Velocidad proporcional (solo con el ventilador encendido)
 *  ---------------------------------------------------------
 *      x    = (t - consigna) / CTRL_BAND_C, limitado a 0..1
 *      duty = CTRL_DUTY_MIN + (100 - CTRL_DUTY_MIN) * x
 *
 *  Con los valores por defecto (consigna 35 C, banda 10 C, minimo 20 %):
 *      t = 35 C -> 20 %      t = 40 C -> 60 %      t = 45 C o mas -> 100 %
 *  Entre consigna - 1 C y la consigna, con el ventilador ya encendido, queda en el minimo (20 %).
 *
 *  Por que el estado inicial es "encendido"
 *  ----------------------------------------
 *  Hasta tener una temperatura valida se supone lo peor: ventilador encendido. El aviso de falta de
 *  temperatura se da recien tras CTRL_NO_TEMP_GRACE_S segundos, porque al arrancar el HTU21 tarda un
 *  ciclo en dar su primera lectura.
 *
 *  Modo manual
 *  -----------
 *  Esta tarea solo se llama con el ventilador en automatico (ver bringup.c). En manual, el duty lo
 *  fijan las teclas, la pantalla o el comando FAN=.
 * ============================================================================
 */


#include "task_ctrl.h"
#include "error_mgr.h"
#include <stdio.h>

/* Estado del control:
 *   s_fan        ventilador que se maneja (lo asigna Ctrl_Init)
 *   s_fan_on     estado de la histeresis: true = el ventilador debe estar encendido
 *   s_no_temp    ya se aviso que no hay temperatura valida (para avisar una sola vez)
 *   s_no_temp_s  segundos seguidos sin temperatura valida
 *   s_last_src   ultima fuente de temperatura usada (para avisar solo cuando cambia) */
static Cooler_t        *s_fan;
static bool             s_fan_on = true;     /* estado de la histeresis */
static bool             s_no_temp;           /* ya se informo que no hay temperatura valida */
static uint8_t          s_no_temp_s;         /* segundos seguidos sin temperatura valida */
/* Segundos sin temperatura valida que se toleran antes de reportar el error */
#ifndef CTRL_NO_TEMP_GRACE_S
#define CTRL_NO_TEMP_GRACE_S 5U
#endif
static control_source_t s_last_src = CTRL_SRC_NONE;

/* ---- Ctrl_SourceName ----
 * Devuelve el nombre de la fuente de temperatura, para los mensajes y para el comando GET. */
const char *Ctrl_SourceName(control_source_t src)
{
    switch (src) {
    case CTRL_SRC_DS18B20: return "DS18B20";
    case CTRL_SRC_HTU21:   return "HTU21";
    case CTRL_SRC_BMP180:  return "BMP180";
    default:               return "ninguna";
    }
}

/* ---- Ctrl_Init ----
 * Guarda el ventilador que se va a controlar y deja el control en su estado inicial seguro: histeresis
 * en "encendido", sin aviso de falta de temperatura y sin fuente elegida. */
void Ctrl_Init(Cooler_t *fan)
{
    s_fan      = fan;
    s_fan_on   = true;            /* hasta tener una lectura valida, ventilador encendido */
    s_no_temp  = false;
    s_no_temp_s = 0U;
    s_last_src = CTRL_SRC_NONE;
}

/* ---- Select_ControlTemp ----
 * Elige la temperatura de control segun valid_mask: primero HTU21, despues BMP180 y, si esta
 * habilitado, DS18B20. Entrega la temperatura y su fuente por los punteros (cualquiera puede ser
 * NULL). Devuelve false si ninguna es valida, y en ese caso la temperatura queda en 0. */
bool Select_ControlTemp(float *temp, control_source_t *src)
{
    const SharedData_t *d = Data_Get();
    float t = 0.0f;
    control_source_t s = CTRL_SRC_NONE;

    /* Se toma la primera fuente valida de la lista, en orden de prioridad */
    /* El control usa la temperatura del AIRE: HTU21 y, de respaldo, BMP180.
     * El DS18B20 mide el liquido y no controla (CTRL_DS18B20_AS_BACKUP=1 lo usa como ultimo recurso). */
    if      ((d->valid_mask & SENS_HTU21)   != 0U) { t = d->temp_htu21;   s = CTRL_SRC_HTU21;   }
    else if ((d->valid_mask & SENS_BMP180)  != 0U) { t = d->temp_bmp180;  s = CTRL_SRC_BMP180;  }
#if CTRL_DS18B20_AS_BACKUP
    else if ((d->valid_mask & SENS_DS18B20) != 0U) { t = d->temp_ds18b20; s = CTRL_SRC_DS18B20; }
#endif

    if (temp != NULL) *temp = t;
    if (src  != NULL) *src  = s;
    return (s != CTRL_SRC_NONE);
}

/* ---- Ctrl_SetSetpoint ----
 * Guarda la consigna pedida por la pantalla o por Bluetooth. Un valor fuera de rango no se rechaza:
 * se lo lleva al limite mas cercano. Solo un NaN se rechaza (un numero distinto de si mismo es NaN). */
bool Ctrl_SetSetpoint(float celsius)
{
    if (celsius != celsius) return false;                 /* NaN */
    if (celsius < CTRL_SETPOINT_MIN_C) celsius = CTRL_SETPOINT_MIN_C;
    if (celsius > CTRL_SETPOINT_MAX_C) celsius = CTRL_SETPOINT_MAX_C;
    Data_Edit()->setpoint = celsius;
    return true;
}

/* ---- Task_Control ----
 * Un ciclo de control; ver la descripcion general del modulo. Si el ventilador no fue asociado con
 * Ctrl_Init no hace nada. */
void Task_Control(void)
{
    SharedData_t *d = Data_Edit();
    float t = 0.0f;
    control_source_t src = CTRL_SRC_NONE;

    if (s_fan == NULL) return;

    /* ---- 1. Consigna ----
     * Se reescribe la consigna ya corregida para que el resto del sistema (pantalla, CSV) vea el
     * mismo valor que usa el control. La condicion "!(sp >= minimo)" tambien atrapa un NaN. */
    /* La consigna siempre dentro de rango; un valor invalido lleva al limite inferior (mas enfriamiento) */
    float sp = d->setpoint;
    if (!(sp >= CTRL_SETPOINT_MIN_C)) sp = CTRL_SETPOINT_MIN_C;
    if (sp > CTRL_SETPOINT_MAX_C)     sp = CTRL_SETPOINT_MAX_C;
    d->setpoint = sp;

    /* ---- 2. Temperatura de control ---- */
    if (!Select_ControlTemp(&t, &src)) {
        /* Sin temperatura: se publica "sin fuente", se manda el ventilador al estado seguro y se deja la
         * histeresis en "encendido" para que, cuando vuelva la lectura, parta de un estado conocido */
        /* Estado seguro: sin temperatura valida el ventilador va al 100 % */
        d->control_source = CTRL_SRC_NONE;
        d->control_temp   = 0.0f;
        (void)Cooler_SafeState(s_fan);
        d->fan_duty = 100.0f;
        s_fan_on    = true;
        s_last_src  = CTRL_SRC_NONE;
        /* El error se reporta una sola vez (s_no_temp) hasta que vuelva una temperatura valida */
        /* Al arrancar el HTU21 tarda un ciclo en dar la primera lectura: se avisa recien tras CTRL_NO_TEMP_GRACE_S segundos */
        if (s_no_temp_s < 255U) s_no_temp_s++;
        if (!s_no_temp && (s_no_temp_s >= CTRL_NO_TEMP_GRACE_S)) {
            s_no_temp = true;
            Error_Report(E_TEMP_ALL_INVALID, SEV_NONCRITICAL, 0U);
            printf("[CTRL] sin temperatura valida: ventilador al 100 %%\r\n");
        }
        return;
    }
    /* Hay temperatura valida: se reinician los avisos de falta de temperatura */
    s_no_temp   = false;
    s_no_temp_s = 0U;

    /* Avisa por consola solo cuando cambia la fuente (por ejemplo si el HTU21 falla y pasa al BMP180) */
    if (src != s_last_src) {
        printf("[CTRL] temperatura de control: %s\r\n", Ctrl_SourceName(src));
        s_last_src = src;
    }
    d->control_temp   = t;
    d->control_source = src;

    /* ---- 3. Histeresis ---- */
    /* Histeresis: enciende en la consigna y apaga CTRL_HYST_C por debajo */
    if (t >= sp)                      s_fan_on = true;
    else if (t <= (sp - CTRL_HYST_C)) s_fan_on = false;

    /* ---- 4. Duty proporcional ----
     * Apagado = 0 %. Encendido = del minimo al 100 % segun cuanto supera t a la consigna. Si t esta
     * apenas por debajo de la consigna (zona de histeresis) x se limita a 0 y queda el minimo. */
    float duty = 0.0f;
    if (s_fan_on) {
        float x = (t - sp) / CTRL_BAND_C;
        if (x < 0.0f) x = 0.0f;
        if (x > 1.0f) x = 1.0f;
        duty = CTRL_DUTY_MIN + ((100.0f - CTRL_DUTY_MIN) * x);
    }

    /* Se aplica el duty al ventilador y se publica lo que el driver tiene como objetivo (no se mide la
     * velocidad real del ventilador) */
    (void)Cooler_SetDuty(s_fan, duty);
    d->fan_duty = Cooler_GetDuty(s_fan);
}
