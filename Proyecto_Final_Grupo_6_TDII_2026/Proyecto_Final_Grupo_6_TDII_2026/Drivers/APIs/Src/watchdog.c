/**
 * @file watchdog.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación del perro guardián independiente (IWDG) por acceso directo a registros.
 * @details Arranca el IWDG, calcula su cuenta de recarga para el timeout pedido y lo refresca. Se usan
 *          los registros y no la capa HAL, de modo que no hace falta habilitar el IWDG en CubeMX.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Que es el IWDG
 *  --------------
 *  Es un contador descendente con su propio reloj (LSI), independiente del reloj principal. Si el
 *  programa no lo "refresca" a tiempo, el contador llega a cero y reinicia el microcontrolador. Asi
 *  se sale de un programa colgado, por ejemplo en un bucle infinito.
 *
 *  Calculo del timeout
 *  -------------------
 *  Con prescaler /64 y LSI nominal de 32 kHz, el contador baja a 500 Hz:
 *      cuenta de recarga = 500 * timeout_ms / 1000        (limitada a 1..4095)
 *  Por ejemplo, 3000 ms -> 1500 cuentas. El LSI real varia de 17 a 47 kHz segun la unidad,
 *  por eso el timeout real puede ser bastante distinto del nominal (ver watchdog.h).
 *
 *  Orden de Wdg_Start
 *  ------------------
 *    1. Escribe la clave de arranque: el IWDG empieza a contar con sus valores por defecto. A
 *       partir de aqui no se puede detener.
 *    2. Escribe la clave que habilita la escritura de prescaler y recarga, y los carga.
 *    3. Espera a que el hardware los tome (hasta 100 ms). Si no los toma, devuelve false.
 *    4. Recarga el contador con el valor nuevo.
 *
 *  Uso en el sistema
 *  -----------------
 *  La MEF lo arranca al terminar INIT y lo refresca dos veces en cada vuelta del lazo
 *  (Wdg_Refresh). La causa de un reinicio por IWDG se detecta al arrancar y queda en reset_cause.
 * ============================================================================
 */


#include "watchdog.h"
#include "main.h"

/* Claves y valores del registro del IWDG:
 *   KEY_RELOAD  recarga el contador (refresco)
 *   KEY_ENABLE  habilita la escritura de PR y RLR
 *   KEY_START   arranca el IWDG
 *   PR_DIV64    valor del registro PR para el prescaler /64
 *   LSI_HZ      frecuencia nominal del oscilador LSI */
#define WDG_KEY_RELOAD  0xAAAAU
#define WDG_KEY_ENABLE  0x5555U
#define WDG_KEY_START   0xCCCCU
#define WDG_PR_DIV64    4U          /* IWDG_PR: 4 = /64 */
#define WDG_LSI_HZ      32000U      /* nominal */

/* true despues de arrancar el IWDG; Wdg_Refresh no escribe nada hasta entonces */
static bool s_active;

/* ---- Wdg_Start ----
 * Arranca el IWDG con el timeout pedido; ver la descripcion general. Devuelve false si el hardware no
 * actualizo PR y RLR a tiempo. Aun asi el IWDG ya quedo corriendo (no se puede detener) y s_active
 * queda en true, por lo que el refresco sigue funcionando. */
bool Wdg_Start(uint32_t timeout_ms)
{
    /* Cuenta de recarga para el timeout pedido, limitada al rango del contador (12 bits) */
    uint32_t reload = ((WDG_LSI_HZ / 64U) * timeout_ms) / 1000U;     /* 500 Hz con /64 */
    if (reload < 1U)      reload = 1U;
    if (reload > 0xFFFU)  reload = 0xFFFU;

    __HAL_DBGMCU_FREEZE_IWDG();               /* con el depurador detenido el IWDG no resetea */

    /* Desde esta linea el IWDG esta corriendo con sus valores por defecto hasta que se carguen los nuevos */
    IWDG->KR = WDG_KEY_START;                 /* arranca (enciende el LSI); desde aqui no se puede detener */
    s_active = true;
    IWDG->KR = WDG_KEY_ENABLE;                /* habilita escritura de PR y RLR */
    IWDG->PR  = WDG_PR_DIV64;
    IWDG->RLR = reload;

    /* Los registros se transfieren al reloj lento del IWDG; el bit de ocupado se limpia al terminar */
    uint32_t t0 = HAL_GetTick();
    while (IWDG->SR != 0U) {                  /* espera a que PR y RLR se actualicen */
        if ((HAL_GetTick() - t0) > 100U) return false;
    }
    IWDG->KR = WDG_KEY_RELOAD;
    return true;
}

/* ---- Wdg_Refresh ----
 * Recarga el contador para evitar el reinicio. Solo escribe si el IWDG ya fue iniciado. */
void Wdg_Refresh(void)
{
    if (s_active) IWDG->KR = WDG_KEY_RELOAD;
}

/* Dice si el IWDG ya fue iniciado */
bool Wdg_IsActive(void) { return s_active; }
