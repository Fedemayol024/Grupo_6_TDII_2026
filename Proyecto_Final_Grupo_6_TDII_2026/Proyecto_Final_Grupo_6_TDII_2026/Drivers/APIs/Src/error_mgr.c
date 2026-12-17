/**
 * @file error_mgr.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación del gestor de errores: registro, conteo y consulta de fallas.
 * @details Mantiene un contador por cada código de falla, la máscara de fallas del ciclo en curso y la
 *          peor severidad vista, y actualiza las banderas de los datos compartidos. No toma decisiones:
 *          eso lo hace la máquina de estados con lo que este módulo le entrega.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Que hace
 *  --------
 *  Cualquier modulo que detecta un problema llama a Error_Report() y sigue su camino: nunca se
 *  detiene el ciclo por una falla. Este modulo anota el hecho en cuatro lugares:
 *
 *    1. s_count[codigo]   cuantas veces ocurrio cada falla desde el arranque (la muestra la pantalla).
 *    2. s_cycle_mask      que codigos ocurrieron en el ciclo actual (un bit por codigo).
 *    3. s_cycle_sev       la peor severidad vista en el ciclo.
 *    4. shared_data       las banderas error_flags y last_error, que lee la pantalla.
 *
 *  Quien consulta
 *  --------------
 *  La MEF llama a Error_TakeCycle() al terminar INIT y al cierre de cada ciclo: obtiene la mascara de
 *  fallas del periodo y la deja en cero para el siguiente. Con esa mascara decide si pasa a ERROR y
 *  que hacer (reintentar, modo degradado o reinicio).
 *
 *  Lo que NO hace
 *  --------------
 *  La severidad que recibe Error_Report() sirve para informar por consola; la clasificacion que
 *  decide la accion (informativa, reintentable o critica) la hace la MEF segun el CODIGO de la falla
 *  (mascaras MASK_INFO, MASK_RETRY y MASK_CRIT en task_mef.c).
 *
 *  Contexto de uso
 *  ---------------
 *  Por diseno se llama solo desde el lazo principal, nunca desde una interrupcion: usa printf y
 *  escribe en los datos compartidos, y no esta protegido contra accesos concurrentes.
 * ============================================================================
 */

#include "error_mgr.h"
#include "shared_data.h"
#include <stdio.h>
#include <stddef.h>

/* Comprobaciones en tiempo de compilacion: si se agregan tantos codigos que ya no entran en la
 * mascara de 32 bits o en la tabla de reintentos de shared_data, el proyecto no compila. */
_Static_assert(E_COUNT <= 32, "error_flags es de 32 bits");
_Static_assert(E_COUNT <= DATA_RETRY_SLOTS, "ampliar DATA_RETRY_SLOTS");

/* ========================================================================== */
/*  1. ESTADO INTERNO                                                         */
/* ========================================================================== */

static uint32_t s_count[E_COUNT];   /* reportes acumulados por codigo (no se reinician) */
static bool     s_new;              /* hubo fallas desde la ultima consulta de Error_HadNew() */
static bool     s_critical;         /* alguna vez se reporto una critica (no se borra hasta el reset) */
static uint32_t s_cycle_mask;       /* codigos reportados en el ciclo actual, un bit por codigo */
static ErrorSev_t s_cycle_sev = SEV_INFO;   /* peor severidad vista en el ciclo actual */

/* Nombres de las fallas para mostrar. Se indexa con el codigo (inicializadores designados), asi
 * el orden de la tabla no tiene que coincidir con el del enum. */
static const char *const k_names[E_COUNT] = {
    [E_NONE]             = "NONE",
    [E_INIT_PERIPH]      = "INIT_PERIPH",
    [E_I2C_BUS]          = "I2C_BUS",
    [E_SENS_TIMEOUT]     = "SENS_TIMEOUT",
    [E_SENS_RANGE]       = "SENS_RANGE",
    [E_SENS_CRC]         = "SENS_CRC",
    [E_TEMP_ALL_INVALID] = "TEMP_ALL_INVALID",
    [E_RTC_INVALID]      = "RTC_INVALID",
    [E_MIC]              = "MIC",
    [E_SD_MOUNT]         = "SD_MOUNT",
    [E_SD_WRITE]         = "SD_WRITE",
    [E_BT_TIMEOUT]       = "BT_TIMEOUT",
    [E_ETH]              = "ETH",
    [E_TFT]              = "TFT",
    [E_PWM_FAULT]        = "PWM_FAULT",
    [E_HARDFAULT]        = "HARDFAULT",
    [E_CLOCK]            = "CLOCK",
    [E_WDT_RESET]        = "WDT_RESET",
    [E_TIMEOUT_STEP]     = "TIMEOUT_STEP"
};

/* Nombres de las severidades, indexados con ErrorSev_t (info, no critica, reintentable, critica) */
static const char *const k_sev[] = { "info", "no critica", "reintentable", "CRITICA" };

/* ========================================================================== */
/*  2. FUNCIONES PUBLICAS                                                     */
/* ========================================================================== */

/* Devuelve el nombre de la falla; protege contra codigos fuera de rango devolviendo "?" */
const char *Error_Name(ErrorCode_t code)
{
    return ((unsigned)code < (unsigned)E_COUNT) ? k_names[code] : "?";
}

/*
 * Registra una falla. Pasos:
 *   1. Descarta codigos invalidos y E_NONE; una severidad fuera de rango se toma como critica
 *      (ante la duda, la mas grave).
 *   2. Suma al contador de ese codigo y marca el ciclo con la falla (mascara y peor severidad).
 *   3. Activa el bit en shared_data->error_flags y guarda el codigo en last_error, que es lo que
 *      muestra la pantalla.
 *   4. Informa por consola solo la primera vez y luego una de cada 60, para no saturar la salida
 *      cuando una falla se repite cada segundo.
 */
/* ------------------------------------------------------------------------- */
void Error_Report(ErrorCode_t code, ErrorSev_t sev, uint32_t origin)
{
    if ((code <= E_NONE) || (code >= E_COUNT)) return;
    if ((unsigned)sev > (unsigned)SEV_CRITICAL) sev = SEV_CRITICAL;

    uint32_t n = ++s_count[code];
    s_new = true;
    if (sev == SEV_CRITICAL) s_critical = true;
    s_cycle_mask |= (1UL << (unsigned)code);       /* un bit por codigo */
    if (sev > s_cycle_sev) s_cycle_sev = sev;      /* se conserva solo la peor del ciclo */

    SharedData_t *d = Data_Edit();
    d->error_flags |= (1UL << (unsigned)code);
    d->last_error   = (uint8_t)code;

    /* Para no inundar la consola: primera vez y luego una de cada 60 */
    if ((n == 1U) || ((n % 60U) == 0U)) {
        printf("[ERR] %s (%s) origen=%s x%lu\r\n",
               Error_Name(code), k_sev[sev], Data_SensorName(origin), (unsigned long)n);
    }
}

/* Devuelve true si hubo fallas desde la ultima llamada y borra la indicacion ("la consume") */
bool Error_HadNew(void)
{
    bool r = s_new;
    s_new = false;
    return r;
}

/*
 * Entrega la mascara de fallas del ciclo y la reinicia. Si se pasa un puntero, devuelve tambien la
 * peor severidad vista (la MEF actual pasa NULL porque clasifica por codigo). Despues de la
 * llamada, mascara y severidad quedan listas para el ciclo siguiente.
 */
uint32_t Error_TakeCycle(ErrorSev_t *sev_max)
{
    uint32_t m = s_cycle_mask;
    if (sev_max != NULL) *sev_max = s_cycle_sev;
    s_cycle_mask = 0U;
    s_cycle_sev  = SEV_INFO;
    return m;
}

/* true si alguna vez se reporto una falla critica (no se borra hasta el proximo reinicio) */
bool     Error_CriticalPending(void) { return s_critical; }

/* Cantidad de reportes de un codigo desde el arranque; 0 si el codigo no es valido */
uint32_t Error_Count(ErrorCode_t code) { return ((unsigned)code < (unsigned)E_COUNT) ? s_count[code] : 0U; }

/* Borra las banderas de los datos compartidos (lo que muestra la pantalla). No toca los
 * contadores ni la mascara del ciclo. */
void Error_ClearFlags(void)
{
    Data_Edit()->error_flags = 0U;
}
