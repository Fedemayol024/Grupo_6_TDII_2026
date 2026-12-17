/**
 * @file task_mef.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación de la máquina de estados del sistema: ciclo de un segundo, presupuestos de tiempo y manejo de errores.
 * @details Cada llamada a MEF_Update() refresca el watchdog, atiende los servicios y ejecuta una sola
 *          etapa. Una vez por segundo recorre ADQUISICIÓN, CONTROL, REGISTRO y COMUNICACIÓN, revisa los
 *          errores nuevos y, si los hay, los clasifica en críticos (estado seguro y reinicio),
 *          reintentables (cuenta por causa y modo degradado) e informativos.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Cooperativo, sin sistema operativo
 *  ----------------------------------
 *  main() llama a MEF_Update() en cada vuelta de while(1). Cada llamada hace tres cosas, en este orden:
 *    1. Refresca el watchdog.
 *    2. Atiende los servicios (Bringup_Service: consola, sensores, pantalla, microfono, Bluetooth,
 *       teclas), salvo en RESET e INIT, donde todavia no estan inicializados.
 *    3. Ejecuta UNA etapa segun el estado actual y decide el estado siguiente.
 *  Como cada etapa es corta y entre etapa y etapa corren los servicios, nada bloquea al resto.
 *
 *  Un ciclo normal (una vez por segundo)
 *  -------------------------------------
 *      IDLE       espera que pase un segundo (Time_Take1s)
 *      ADQUISICION -> CONTROL -> REGISTRO -> COMUNICACION     (siempre siguen en ese orden)
 *      CIERRE     mira si aparecieron errores nuevos
 *                   sin errores -> reinicia las cuentas de reintentos, actualiza el modo y vuelve a IDLE
 *                   con errores -> ERROR
 *      ERROR      clasifica los errores y vuelve a IDLE
 *
 *  Presupuesto de tiempo
 *  ---------------------
 *  Cada etapa se mide con el contador de ciclos del procesador (DWT). Si tarda mas que su presupuesto
 *  se cuenta como E_TIMEOUT_STEP, que es solo informativo: no cambia el flujo, y se imprime el aviso
 *  las primeras 3 veces y despues cada 30.
 *
 *  Clasificacion de errores (estado ERROR)
 *  ---------------------------------------
 *      MASK_INFO   E_TIMEOUT_STEP, E_WDT_RESET: solo informativos, no llevan a ERROR.
 *      MASK_CRIT   E_PWM_FAULT, E_HARDFAULT, E_CLOCK: estado seguro del ventilador y reinicio.
 *      MASK_RETRY  E_INIT_PERIPH, E_I2C_BUS, E_SD_MOUNT, E_SD_WRITE: se cuenta cuantos ciclos seguidos
 *                  aparece cada causa; al llegar a MEF_RETRY_MAX (3) se pasa a modo degradado. La unica
 *                  esencial es E_I2C_BUS: si ademas la linea SDA sigue en bajo, se reinicia.
 *      otros       cualquier otro error (por ejemplo un sensor sin respuesta) se registra pero no tiene
 *                  tratamiento aqui: el estado ERROR solo enciende el LED de error por un ciclo.
 *
 *  Watchdog
 *  --------
 *  El IWDG se inicia al terminar INIT (una vez activo no se puede detener) y se refresca dos veces por
 *  vuelta. Si el lazo se cuelga, el IWDG reinicia la placa y la causa queda registrada como "IWDG".
 * ============================================================================
 */


#include "task_mef.h"
#include "bringup.h"
#include "watchdog.h"
#include "error_mgr.h"
#include "shared_data.h"
#include "time_service.h"
#include "bus_i2c.h"
#include "main.h"
#include <stdio.h>
#include <string.h>

/* Estado de la maquina:
 *   s_state            estado actual
 *   s_err_mask         errores del ciclo, un bit por codigo, que ERROR todavia tiene que clasificar
 *   s_retry_n[]        ciclos seguidos con cada causa reintentable
 *   s_retry_exhausted  alguna causa agoto sus reintentos (modo degradado)
 *   s_step_t0          instante en que empezo la etapa que se esta midiendo
 *   s_over_count       cantidad de etapas que superaron su presupuesto */
static mef_state_t s_state = MEF_RESET;
static uint32_t    s_err_mask;                       /* fallas pendientes de clasificar (las deja INIT o CIERRE) */
static uint8_t     s_retry_n[E_COUNT];               /* reintentos consecutivos por causa */
static bool        s_retry_exhausted;                /* alguna causa agoto sus reintentos: modo degradado */
static uint32_t    s_step_t0;
static uint32_t    s_over_count;

/* Mascaras de clasificacion; ver la descripcion general. Cada una tiene un bit por codigo de error */
/* Fallas que no cuentan como "nuevas" para pasar a ERROR (solo informativas) */
#define MASK_INFO   ((1UL << E_TIMEOUT_STEP) | (1UL << E_WDT_RESET))
#define MASK_CRIT   ((1UL << E_PWM_FAULT) | (1UL << E_HARDFAULT) | (1UL << E_CLOCK))
#define MASK_RETRY  ((1UL << E_INIT_PERIPH) | (1UL << E_I2C_BUS) | (1UL << E_SD_MOUNT) | (1UL << E_SD_WRITE))

/* Nombres de los estados, en el mismo orden que el enum mef_state_t */
static const char *const k_names[MEF_STATE_COUNT] = {
    "RESET", "INIT", "IDLE", "ADQUISICION", "CONTROL", "REGISTRO", "COMUNICACION", "CIERRE", "ERROR"
};

/* Nombre de un estado (o "?" si el valor no es valido) y consulta del estado actual */
const char *MEF_StateName(mef_state_t s) { return ((unsigned)s < (unsigned)MEF_STATE_COUNT) ? k_names[s] : "?"; }
mef_state_t MEF_GetState(void) { return s_state; }

/* ---- go ----
 * Pasa al estado siguiente. Con MEF_TRACE = 1 imprime cada transicion. */
static void go(mef_state_t next)
{
#if MEF_TRACE
    printf("[MEF] %s -> %s\r\n", k_names[s_state], k_names[next]);
#endif
    s_state = next;
}

/* ---- step_begin / step_end ----
 * step_begin marca el instante de comienzo. step_end calcula cuanto duro la etapa en microsegundos
 * y, si supera el presupuesto, lo anota como E_TIMEOUT_STEP (informativo) y avisa por consola. */
/* Mide cada etapa con el contador de ciclos (DWT) y avisa si supera su presupuesto */
static void step_begin(void) { s_step_t0 = Time_Cycles(); }

static void step_end(const char *name, uint32_t budget_us)
{
    uint32_t us = Time_CyclesToUs(Time_Cycles() - s_step_t0);
    if (us <= budget_us) return;
    Error_Report(E_TIMEOUT_STEP, SEV_INFO, 0U);
    s_over_count++;
    if ((s_over_count <= 3U) || ((s_over_count % 30U) == 0U)) {
        printf("[MEF] etapa %s tardo %lu us (presupuesto %lu us), x%lu\r\n", name,
               (unsigned long)us, (unsigned long)budget_us, (unsigned long)s_over_count);
    }
}

/* ---- led_error ----
 * Enciende o apaga el LED de error (LD3), siempre que la placa lo tenga definido. */
static void led_error(bool on)
{
#ifdef LD3_Pin
    HAL_GPIO_WritePin(LD3_GPIO_Port, LD3_Pin, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
#else
    (void)on;
#endif
}

/* ---- safe_reset ----
 * Reinicio ordenado: avisa por consola, deja el ventilador en estado seguro (100 %), espera hasta
 * 150 ms a que la consola termine de transmitir y resetea el microcontrolador. No vuelve. */
/* Reinicio ordenado: estado seguro del ventilador, deja salir la consola y resetea */
static void safe_reset(const char *why)
{
    printf("[MEF] %s: estado seguro y RESET\r\n", why);
    Bringup_FanSafe();
    Bringup_Flush(150U);
    NVIC_SystemReset();
}

/* ------------------------------------------------------------------------- */
/* ---- MEF_Init ----
 * Deja la maquina en RESET. Se llama una vez antes del lazo principal. */
void MEF_Init(void)
{
    s_state = MEF_RESET;
}

/* ------------------------------------------------------------------------- */
/* ---- st_reset ----
 * Estado inicial: pasa a INIT. */
static void st_reset(void)
{
    go(MEF_INIT);        /* la causa del reset la lee y guarda Bringup_HwInit() al arrancar la consola */
}

/* ---- st_init ----
 * Inicializa todo el hardware (Bringup_HwInit), anota si el reinicio anterior fue del watchdog, inicia
 * el IWDG, descarta el tiempo que consumio la inicializacion y revisa si algun periferico fallo: si
 * es asi va a ERROR para clasificarlo; si no, a IDLE. */
static void st_init(void)
{
    Bringup_HwInit();    /* I2C, 1-Wire, ADC+DMA, SPI, UART, PWM, RTC, FatFS, TFT (cada uno con su timeout) */

    if (strcmp(Data_Get()->reset_cause, "IWDG") == 0) Error_Report(E_WDT_RESET, SEV_INFO, 0U);

    /* El IWDG se inicia aqui, al terminar INIT: no se puede detener una vez activo */
    if (Wdg_Start(WDG_TIMEOUT_MS)) printf("[MEF] IWDG iniciado, timeout nominal %lu ms\r\n", (unsigned long)WDG_TIMEOUT_MS);
    else                           printf("[MEF] IWDG: no se pudo configurar\r\n");

    Time_Poll();         /* descarta el tiempo consumido por INIT */
    (void)Time_Take1s();

    s_err_mask = Error_TakeCycle(NULL) & ~MASK_INFO;
    go((s_err_mask != 0U) ? MEF_ERROR : MEF_IDLE);       /* falla algun periferico -> ERROR (lo clasifica) */
}

/* ---- st_idle ----
 * Espera: cuando pasa un segundo empieza un ciclo (ADQUISICION). */
static void st_idle(void)
{
    if (Time_Take1s()) go(MEF_ACQ);
}

/* ---- st_acq, st_control, st_log, st_comm ----
 * Las cuatro etapas del ciclo siguen el mismo patron: medir el tiempo, ejecutar el paso y pasar a la
 * etapa siguiente sin importar si hubo errores (los errores solo se registran y se tratan en el
 * cierre del ciclo). */
static void st_acq(void)
{
    step_begin();
    Bringup_StepAcq();
    step_end("ADQUISICION", MEF_BUDGET_ACQ_US);
    go(MEF_CONTROL);     /* siempre sigue a CONTROL: los errores solo se registran */
}

static void st_control(void)
{
    step_begin();
    Bringup_StepControl();
    step_end("CONTROL", MEF_BUDGET_CONTROL_US);
    go(MEF_LOG);
}

static void st_log(void)
{
    step_begin();
    Bringup_StepLog();   /* si no hay SD se omite; una falla de escritura queda marcada y sigue */
    step_end("REGISTRO", MEF_BUDGET_LOG_US);
    go(MEF_COMM);
}

static void st_comm(void)
{
    step_begin();
    Bringup_StepComm();  /* consola y Bluetooth; la HMI se atiende en cada vuelta */
    step_end("COMUNICACION", MEF_BUDGET_COMM_US);
    go(MEF_CYCLE_END);
}

/* ---- update_mode ----
 * Fija el modo del sistema: degradado si alguna funcion esta omitida o si se agotaron reintentos de
 * alguna causa; normal en caso contrario. */
static void update_mode(void)
{
    SharedData_t *d = Data_Edit();
    d->mode = ((d->degraded_mask != 0U) || s_retry_exhausted) ? MODE_DEGRADED : MODE_NORMAL;
}

/* ---- st_cycle_end ----
 * Cierre del ciclo: toma los errores nuevos (sin los informativos). Si no hay, reinicia las cuentas
 * de reintentos, actualiza el modo y apaga o enciende el LED segun si hay modo degradado, y vuelve a
 * IDLE. Si hay, pasa a ERROR. */
static void st_cycle_end(void)
{
    s_err_mask = Error_TakeCycle(NULL) & ~MASK_INFO;
    if (s_err_mask == 0U) {
        memset(s_retry_n, 0, sizeof s_retry_n);          /* ciclo sin errores nuevos: n = 0 */
        s_retry_exhausted = false;
        update_mode();
        led_error(Data_Get()->mode == MODE_DEGRADED);
        go(MEF_IDLE);
    } else {
        go(MEF_ERROR);
    }
}

/* ---- st_error ----
 * Trata los errores del ciclo en este orden:
 *   1. Criticos: lista cada uno por consola y reinicia con estado seguro.
 *   2. Reintentables: suma uno a la cuenta de cada causa presente. Mientras no llegue a
 *      MEF_RETRY_MAX no hace nada (se supone que el modulo se recupera solo). Al llegar, pasa a modo
 *      degradado; la excepcion es E_I2C_BUS con SDA en bajo, que reinicia.
 *   3. Actualiza el modo, enciende el LED de error y vuelve a IDLE.
 * Los errores que no estan en ninguna mascara no se tratan: llegan hasta aqui, encienden el LED un
 * ciclo y se olvidan. */
static void st_error(void)
{
    uint32_t m = s_err_mask;
    s_err_mask = 0U;

    /* Criticas: estado seguro y RESET */
    if ((m & MASK_CRIT) != 0U) {
        for (uint8_t c = 1U; c < (uint8_t)E_COUNT; c++) {
            if ((m & MASK_CRIT & (1UL << c)) != 0U) printf("[MEF] falla critica: %s\r\n", Error_Name((ErrorCode_t)c));
        }
        safe_reset("falla critica");
    }

    /* Reintentables: se cuenta por causa; al agotar reintentos, esencial -> RESET, resto -> degradado */
    for (uint8_t c = 1U; c < (uint8_t)E_COUNT; c++) {
        uint32_t bit = 1UL << c;
        if ((m & MASK_RETRY & bit) == 0U) continue;

        if (s_retry_n[c] < 255U) s_retry_n[c]++;
        if (s_retry_n[c] < MEF_RETRY_MAX) continue;      /* aun reintenta (cada modulo se recupera solo) */

        if (c == (uint8_t)E_I2C_BUS) {
            /* Esencial: solo el RESET ayuda si la linea SDA sigue colgada; si el bus esta libre y los
             * sensores no contestan, es de los sensores (no del bus) y se sigue degradado. */
            bool scl = true, sda = true;
            I2C_ReadLines(&scl, &sda);
            if (!sda) safe_reset("bus I2C colgado tras reintentos");
        }
        if (!s_retry_exhausted) {
            printf("[MEF] %s agoto %u reintentos: modo degradado\r\n", Error_Name((ErrorCode_t)c), (unsigned)MEF_RETRY_MAX);
        }
        s_retry_exhausted = true;
    }

    update_mode();
    led_error(true);                                      /* avisa por LED; la HMI muestra el ultimo error */
    go(MEF_IDLE);
}

/* ------------------------------------------------------------------------- */
/* ---- MEF_Update ----
 * Una vuelta del planificador: refresca el watchdog, atiende los servicios y ejecuta una etapa. El
 * segundo refresco, despues de los servicios, cubre el caso de que estos tarden. Un estado fuera de
 * rango vuelve a RESET. */
void MEF_Update(void)
{
    Wdg_Refresh();                                        /* en cada vuelta del super-loop */

    if ((s_state != MEF_RESET) && (s_state != MEF_INIT)) {
        Bringup_Service();                                /* consola, sensores, HMI, microfono, BT, teclas */
        Wdg_Refresh();
    }

    switch (s_state) {
    case MEF_RESET:     st_reset();     break;
    case MEF_INIT:      st_init();      break;
    case MEF_IDLE:      st_idle();      break;
    case MEF_ACQ:       st_acq();       break;
    case MEF_CONTROL:   st_control();   break;
    case MEF_LOG:       st_log();       break;
    case MEF_COMM:      st_comm();      break;
    case MEF_CYCLE_END: st_cycle_end(); break;
    case MEF_ERROR:     st_error();     break;
    default:            go(MEF_RESET);  break;
    }
}
