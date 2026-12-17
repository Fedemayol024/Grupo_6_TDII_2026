/**
 * @file time_service.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación de la base de tiempos, la hora del sistema y la medición con el contador DWT.
 * @details Genera las banderas de 200 ms y 1 s comparando HAL_GetTick() con el próximo vencimiento,
 *          cuenta los periodos que el lazo no atendió a tiempo, guarda la última hora válida del RTC y la
 *          entrega como texto o como fecha FAT.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Periodos sin interrupciones
 *  ---------------------------
 *  No hay un timer dedicado. Time_Poll(), llamada en cada vuelta del lazo, compara la hora actual
 *  (HAL_GetTick, en milisegundos) con el proximo vencimiento de cada periodo. Al vencer levanta una
 *  bandera "pendiente"; quien la consulta con Time_Take200ms() o Time_Take1s() la consume.
 *
 *      pantalla  : cada 200 ms      ciclo del sistema : cada 1 s
 *
 *  Atrasos (overruns)
 *  ------------------
 *  Si vence un periodo y la bandera anterior todavia no fue consumida, el lazo se atraso: se cuenta
 *  un overrun. Si el atraso es de mas de un periodo, se cuenta otro y se resincroniza el proximo
 *  vencimiento. Los contadores se muestran en la pantalla de Sistema y por consola.
 *
 *  Comparaciones seguras
 *  ---------------------
 *  Los instantes se comparan restando y mirando el signo ((int32_t)(a - b)), no con "<". Asi siguen
 *  funcionando cuando HAL_GetTick da la vuelta (cada ~49 dias). Lo mismo vale para Tick_Elapsed.
 *
 *  Contador de ciclos (DWT)
 *  ------------------------
 *  El contador DWT cuenta los ciclos del procesador (180 MHz). Sirve para medir cuanto tarda cada
 *  etapa de la MEF y para esperas de microsegundos. Es de 32 bits: da la vuelta cada unos 23,8 s,
 *  por lo que solo sirve para medir intervalos mas cortos que eso.
 *
 *  Hora del sistema
 *  ----------------
 *  s_now guarda la ultima hora valida del DS3231, que copia la tarea de adquisicion. Si la hora
 *  no es valida, Time_Format muestra el tiempo desde el arranque (T+segundos) y Time_GetFatTime
 *  devuelve una fecha fija, para que FatFS tenga siempre una fecha con la cual marcar los archivos.
 * ============================================================================
 */


#include "time_service.h"
#include <stdio.h>

/* Un periodo: proximo vencimiento (next), duracion (period), bandera de periodo pendiente de atender
 * (pending) y cantidad de atrasos (overruns). */
typedef struct {
    uint32_t next;
    uint32_t period;
    bool     pending;
    uint32_t overruns;
} periodic_t;

/* Los dos periodos: s_ui (pantalla, 200 ms) y s_cycle (ciclo del sistema, 1 s) */
static periodic_t s_ui;
static periodic_t s_cycle;

/* Ultima hora valida recibida del RTC y si hoy es valida */
static DS3231_Time s_now;
static bool        s_now_valid = false;

/* ---- periodic_start ----
 * Arma un periodo: el primer vencimiento es dentro de "period" milisegundos y borra la bandera y
 * el contador de atrasos. */
static void periodic_start(periodic_t *p, uint32_t period)
{
    p->period   = period;
    p->next     = HAL_GetTick() + period;
    p->pending  = false;
    p->overruns = 0;
}

/* ---- periodic_update ----
 * Revisa si vencio el periodo. Si vencio: cuenta un atraso si la bandera anterior seguia sin atender,
 * levanta la bandera y programa el vencimiento siguiente sumando un periodo (asi no se acumula
 * deriva). Si despues de eso todavia esta vencido, el atraso fue de mas de un periodo y se
 * resincroniza a partir de ahora. */
static void periodic_update(periodic_t *p, uint32_t now)
{
    if ((int32_t)(now - p->next) < 0) return;

    if (p->pending) p->overruns++;      /* el periodo anterior no se atendio */
    p->pending = true;
    p->next   += p->period;

    /* Si seguimos vencidos tras sumar un periodo, el lazo estuvo detenido mas de un periodo */
    if ((int32_t)(now - p->next) >= 0) { /* atraso de mas de un periodo: resincroniza */
        p->overruns++;
        p->next = now + p->period;
    }
}

/* ---- periodic_take ----
 * Devuelve true una sola vez por periodo: lee la bandera y la borra en el mismo paso. */
static bool periodic_take(periodic_t *p)
{
    if (!p->pending) return false;
    p->pending = false;
    return true;
}

/* ---- Time_Init ----
 * Habilita y pone a cero el contador de ciclos DWT y arma los dos periodos. En un Cortex-M7 hace
 * falta ademas desbloquear el DWT; en el Cortex-M4 de esta placa esa parte no se compila. */
void Time_Init(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
#if (__CORTEX_M == 7U)
    DWT->LAR = 0xC5ACCE55U;            /* desbloqueo necesario en Cortex-M7 (F7) */
#endif
    DWT->CYCCNT = 0;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;

    periodic_start(&s_ui,    TIME_PERIOD_UI_MS);
    periodic_start(&s_cycle, TIME_PERIOD_CYCLE_MS);
}

/* ---- Time_Poll ----
 * Se llama en cada vuelta del lazo principal: actualiza las banderas de los dos periodos. */
void Time_Poll(void)
{
    uint32_t now = HAL_GetTick();
    periodic_update(&s_ui, now);
    periodic_update(&s_cycle, now);
}

/* ---- Time_Take200ms / Time_Take1s / Time_Overruns... ----
 * Consumen la bandera de cada periodo y entregan la cuenta de atrasos. */
bool Time_Take200ms(void)       { return periodic_take(&s_ui); }
bool Time_Take1s(void)          { return periodic_take(&s_cycle); }
uint32_t Time_Overruns200ms(void) { return s_ui.overruns; }
uint32_t Time_Overruns1s(void)    { return s_cycle.overruns; }

/* ---- Time_CyclesToUs ----
 * Convierte ciclos del procesador a microsegundos dividiendo por los MHz del reloj del sistema. */
uint32_t Time_CyclesToUs(uint32_t cycles)
{
    uint32_t mhz = SystemCoreClock / 1000000U;
    return mhz ? (cycles / mhz) : 0U;
}

/* ---- Time_DelayUs ----
 * Espera activa: gira en un bucle hasta que el contador de ciclos avanza lo que corresponde a "us"
 * microsegundos. Bloquea la CPU, por eso solo se usa para esperas muy cortas. */
void Time_DelayUs(uint32_t us)
{
    uint32_t cycles = us * (SystemCoreClock / 1000000U);
    uint32_t t0 = DWT->CYCCNT;
    while ((uint32_t)(DWT->CYCCNT - t0) < cycles) { }
}

/* ---- Time_SetNow ----
 * Guarda la hora recibida del RTC si es valida; si no lo es (o el puntero es NULL) solo marca la hora
 * como no valida, y deja la ultima guardada sin usar. */
void Time_SetNow(const DS3231_Time *t, bool valid)
{
    if (valid && t != NULL) {
        s_now = *t;
        s_now_valid = true;
    } else {
        s_now_valid = false;
    }
}

/* ---- Time_IsValid ----
 * Dice si la hora guardada es valida. */
bool Time_IsValid(void) { return s_now_valid; }

/* ---- Time_Format ----
 * Escribe la hora en texto en "buf" (de "len" bytes): "20aa-mm-dd hh:mm:ss" con hora valida, o
 * "T+segundos.milisegundos" desde el arranque si no. */
void Time_Format(char *buf, size_t len)
{
    if (buf == NULL || len == 0) return;

    if (s_now_valid) {
        snprintf(buf, len, "20%02u-%02u-%02u %02u:%02u:%02u",
                 (unsigned)s_now.year, (unsigned)s_now.month, (unsigned)s_now.day_of_month,
                 (unsigned)s_now.hours, (unsigned)s_now.minutes, (unsigned)s_now.seconds);
    } else {
        uint32_t ms = HAL_GetTick();
        snprintf(buf, len, "T+%lu.%03lu", (unsigned long)(ms / 1000U), (unsigned long)(ms % 1000U));
    }
}

/* ---- Time_GetFatTime ----
 * Devuelve la fecha y hora en el formato de 32 bits de FAT, que FatFS usa para marcar los archivos:
 *   bits 31..25 anio desde 1980 | 24..21 mes | 20..16 dia | 15..11 hora | 10..5 minuto | 4..0 segundo/2
 * Sin hora valida usa 2026-01-01 00:00:00. */
uint32_t Time_GetFatTime(void)
{
    uint32_t y = 2026, mo = 1, d = 1, h = 0, mi = 0, s = 0;

    if (s_now_valid) {
        y  = 2000U + s_now.year;
        mo = s_now.month;
        d  = s_now.day_of_month;
        h  = s_now.hours;
        mi = s_now.minutes;
        s  = s_now.seconds;
    }
    /* Se arma el valor desplazando cada campo a su posicion; los segundos se guardan de a 2 */
    return ((y - 1980U) << 25) | (mo << 21) | (d << 16) | (h << 11) | (mi << 5) | (s / 2U);
}
