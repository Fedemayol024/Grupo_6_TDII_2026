/**
 * @file cooler_mosfet_STM32.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación del driver de un cooler de 2 hilos controlado por PWM a través de un MOSFET.
 * @details Convierte un porcentaje de ventilador encendido en el valor de comparación del timer, teniendo en
 *          cuenta la polaridad del canal y la inversión de la etapa externa. Implementa el duty mínimo, el
 *          arranque asistido sin bloqueo, el cambio de frecuencia en caliente, el estado seguro y el
 *          autocontrol del PWM.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Idea central
 *  ------------
 *  El PWM del timer se cuenta de 0 a ARR y el canal compara con CCR. En PWM modo 1 el pin esta en su
 *  nivel ACTIVO mientras CNT < CCR. La fraccion de tiempo activa es entonces CCR / (ARR + 1).
 *  Todo el driver gira alrededor de una pregunta: "para que el ventilador este encendido el X % del
 *  tiempo, que CCR hay que cargar?". La respuesta depende de dos cosas:
 *
 *    a) Polaridad del canal (bit CCxP de CCER, la fija CubeMX): decide si el nivel activo es alto o bajo.
 *    b) Si la etapa de potencia invierte la senal (hw_inverts): con el transistor NPN del proyecto,
 *       pin en alto = ventilador apagado.
 *
 *  Ejemplo del proyecto: polaridad LOW en CubeMX (nivel activo = bajo) y etapa que invierte
 *  (ventilador encendido con el pin en bajo). El nivel activo coincide con el de encendido, asi que la
 *  fraccion activa ES el duty. Con CCR mayor que ARR el pin queda siempre en bajo: ventilador al 100 %
 *  desde el primer instante, aun antes de que el firmware configure nada.
 *
 *  Estados del ventilador
 *  ----------------------
 *    target   lo que pidio el control (ya limitado a 0-100 % y al duty minimo).
 *    duty     lo que realmente esta aplicado en el timer. Difiere de target solo durante el
 *             arranque asistido (kicking): ahi duty = 100 % y target es el valor al que se pasara.
 *
 *  Arranque asistido
 *  -----------------
 *  Un ventilador de 2 hilos con PWM sobre la alimentacion puede no arrancar con duty intermedio.
 *  Cuando se pasa de apagado (target = 0) a encendido, se aplica 100 % durante kick_ms y recien
 *  despues el duty pedido. Cooler_Process() detecta el fin del tiempo en cada vuelta del lazo.
 *
 *  Falla segura
 *  ------------
 *  Todo lo dudoso termina en 100 %: valores NaN, PWM detenido (Cooler_SafeState lo reinicia),
 *  inicializacion del driver. Nunca se llega a 0 % por un error.
 * ============================================================================
 */

#include <cooler_mosfet_STM32.h>

/* Valor del campo OCxM que corresponde a PWM modo 1 (binario 110) */
#define COOLER_PWM_MODE1   0x6U

/* ========================================================================== */
/*  1. FUNCIONES AUXILIARES INTERNAS (leen registros del timer)               */
/* ========================================================================== */

/* ------------------------------------------------------------------------- */
/* Verifica que el canal pedido sea uno de los cuatro canales de un timer */
static bool channel_valid(uint32_t ch)
{
    return (ch == TIM_CHANNEL_1) || (ch == TIM_CHANNEL_2) || (ch == TIM_CHANNEL_3) || (ch == TIM_CHANNEL_4);
}

/* Campo OCxM (bits 6:4 para los canales 1 y 3, bits 14:12 para el 2 y el 4) */
/* Devuelve el modo de salida del canal leyendo CCMR1 (canales 1 y 2) o CCMR2 (canales 3 y 4).
 * Se usa solo para comprobar al inicio que el canal este en PWM modo 1 (valor 6). */
static uint32_t oc_mode(const TIM_TypeDef *t, uint32_t ch)
{
    switch (ch) {
    case TIM_CHANNEL_1: return (t->CCMR1 >> 4U)  & 0x7U;
    case TIM_CHANNEL_2: return (t->CCMR1 >> 12U) & 0x7U;
    case TIM_CHANNEL_3: return (t->CCMR2 >> 4U)  & 0x7U;
    default:            return (t->CCMR2 >> 12U) & 0x7U;
    }
}

/* Polaridad real del canal: CCxP = 0 -> activo en alto. Con TIM_CHANNEL_x = 0, 4, 8, 12 el bit es canal + 1 */
/* Lee la polaridad directamente del registro CCER en vez de suponerla, asi el driver funciona
 * tanto si en CubeMX se eligio "CH Polarity = High" como "Low". Los bits CC1P, CC2P, CC3P y CC4P
 * estan en las posiciones 1, 5, 9 y 13, que son TIM_CHANNEL_x + 1. */
static bool active_high(const Cooler_t *dev)
{
    return (((dev->htim->Instance->CCER >> (dev->channel + 1U)) & 1U) == 0U);
}

/* Devuelve true si el contador del timer esta habilitado (CEN) y la salida del canal tambien (CCxE).
 * Los bits CC1E, CC2E, CC3E y CC4E estan en las posiciones 0, 4, 8 y 12, que son TIM_CHANNEL_x. */
static bool is_running(const Cooler_t *dev)
{
    const TIM_TypeDef *t = dev->htim->Instance;
    return ((t->CR1 & TIM_CR1_CEN) != 0U) && (((t->CCER >> dev->channel) & 1U) != 0U);
}

/* Indica si el timer cuelga del bus APB2 (en la familia F4: TIM1, TIM8, TIM9, TIM10 y TIM11).
 * Los demas (TIM2 a TIM7, TIM12 a TIM14) estan en APB1. Cada comprobacion esta protegida con
 * #if defined para que el driver compile en chips que no tengan ese timer. */
static bool is_apb2_timer(const TIM_TypeDef *t)
{
    (void)t;
#if defined(TIM1)
    if (t == TIM1) return true;
#endif
#if defined(TIM8)
    if (t == TIM8) return true;
#endif
#if defined(TIM9)
    if (t == TIM9) return true;
#endif
#if defined(TIM10)
    if (t == TIM10) return true;
#endif
#if defined(TIM11)
    if (t == TIM11) return true;
#endif
    return false;
}

/* Reloj de entrada del timer: el doble de PCLK cuando el prescaler del bus no es 1 */
/* Ejemplo del proyecto: TIM4 esta en APB1; PCLK1 = 45 MHz y HCLK = 180 MHz (prescaler 4, distinto de 1),
 * por lo tanto el timer corre a 90 MHz. Si PCLK fuera igual a HCLK, el timer correria a PCLK.
 * Nota: no contempla el bit TIMPRE de RCC_DCKCFGR (no usado en este proyecto). */
static uint32_t timer_clock_hz(const Cooler_t *dev)
{
    uint32_t pclk = is_apb2_timer(dev->htim->Instance) ? HAL_RCC_GetPCLK2Freq() : HAL_RCC_GetPCLK1Freq();
    return (pclk == HAL_RCC_GetHCLKFreq()) ? pclk : (2U * pclk);
}

/* ========================================================================== */
/*  2. CONVERSION DE DUTY A VALOR DE COMPARACION                              */
/* ========================================================================== */

/* Valor de comparacion para un % de ventilador encendido.
 * En PWM modo 1 el pin esta en su nivel ACTIVO mientras CNT < CCR, o sea una fraccion CCR / (ARR + 1).
 * El ventilador esta encendido con el pin en alto si la etapa no invierte, y con el pin en bajo si invierte.
 * Si el nivel activo coincide con el nivel de encendido, la fraccion activa es el duty; si no, es el resto. */
/*
 * Resumen de la tabla de verdad (match = nivel activo coincide con nivel de encendido):
 *
 *     canal activo en...   etapa invierte?   ventilador encendido con pin...   match
 *     alto                 no                alto                              si
 *     bajo                 no                alto                              no  -> frac = 1 - duty
 *     alto                 si                bajo                              no  -> frac = 1 - duty
 *     bajo                 si                bajo (caso del proyecto)          si
 *
 * El +0.5 redondea al entero mas cercano. Si el resultado es 0 o menor devuelve 0 (pin siempre en
 * nivel inactivo); si alcanza el periodo completo devuelve period, que es mayor que ARR, y el pin
 * queda siempre en nivel activo.
 */
static uint32_t duty_to_ccr(const Cooler_t *dev, float percent)
{
    uint32_t period = __HAL_TIM_GET_AUTORELOAD(dev->htim) + 1U;
    bool match = (active_high(dev) != dev->hw_inverts);
    float frac = percent / 100.0f;

    if (!match) frac = 1.0f - frac;

    float c = (frac * (float)period) + 0.5f;
    if (c <= 0.0f)            return 0U;
    if (c >= (float)period)   return period;     /* CCR > ARR: el pin queda siempre en nivel activo */
    return (uint32_t)c;
}

/* Aplica un duty al timer: carga el CCR y anota el valor en dev->duty (lo realmente aplicado).
 * No toca dev->target; eso lo decide quien llama. */
static void apply(Cooler_t *dev, float percent)
{
    __HAL_TIM_SET_COMPARE(dev->htim, dev->channel, duty_to_ccr(dev, percent));
    dev->duty = percent;
}

/* Detiene y vuelve a arrancar el PWM del canal. Se usa cuando se detecta que quedo detenido. */
static Cooler_Status_t restart(Cooler_t *dev)
{
    (void)HAL_TIM_PWM_Stop(dev->htim, dev->channel);
    return (HAL_TIM_PWM_Start(dev->htim, dev->channel) == HAL_OK) ? COOLER_OK : COOLER_ERR_HAL;
}

/* ========================================================================== */
/*  3. FUNCIONES PUBLICAS                                                     */
/* ========================================================================== */

/*
 * Cooler_Init: prepara la instancia y arranca el PWM en 100 %.
 * Valida los parametros y el estado del timer (ARR distinto de 0 y de 0xFFFFFFFF, canal en
 * PWM modo 1). El CCR se carga ANTES de arrancar el PWM, para que desde el primer pulso el
 * ventilador este al maximo. Si algo falla, dev->initialized queda en false.
 */
/* ------------------------------------------------------------------------- */
Cooler_Status_t Cooler_Init(Cooler_t *dev, TIM_HandleTypeDef *htim, uint32_t channel, bool hw_inverts)
{
    if ((dev == NULL) || (htim == NULL) || (htim->Instance == NULL) || !channel_valid(channel)) {
        return COOLER_ERR_PARAM;
    }

    /* Valores iniciales: todo en estado seguro y sin funciones opcionales */
    dev->initialized = false;
    dev->htim        = htim;
    dev->channel     = channel;
    dev->hw_inverts  = hw_inverts;
    dev->min_duty    = 0.0f;
    dev->duty        = 100.0f;
    dev->target      = 100.0f;
    dev->kick_ms     = 0U;
    dev->kick_start  = 0U;
    dev->kicking     = false;

    uint32_t arr = __HAL_TIM_GET_AUTORELOAD(htim);
    if ((arr == 0U) || (arr == 0xFFFFFFFFU)) return COOLER_ERR_PARAM;   /* timer sin configurar por CubeMX */
    if (oc_mode(htim->Instance, channel) != COOLER_PWM_MODE1) return COOLER_ERR_PARAM;

    apply(dev, 100.0f);                                   /* arranca en estado seguro */
    if (HAL_TIM_PWM_Start(htim, channel) != HAL_OK) return COOLER_ERR_HAL;

    dev->initialized = true;
    return COOLER_OK;
}

/*
 * Cooler_SetDuty: pide un porcentaje de ventilador encendido.
 *
 * Pasos:
 *   1. NaN -> estado seguro y error (ante la duda, ventilador al maximo).
 *   2. Se limita a 0-100 %; un valor entre 0 y min_duty se sube a min_duty.
 *   3. Se decide como aplicarlo:
 *        - 0 %: apaga y cancela cualquier arranque asistido.
 *        - ya en arranque asistido: si piden 100 % lo termina; si no, el 100 % sigue y
 *          Cooler_Process() pasara al nuevo valor cuando termine el tiempo.
 *        - de apagado a encendido con arranque asistido activo: aplica 100 % y arranca el
 *          temporizador (salvo que lo pedido ya sea 100 %).
 *        - caso normal: aplica directamente.
 * was_off se calcula con el target anterior, por eso el primer pedido tras Cooler_Init() (target
 * inicial 100 %) no dispara arranque asistido.
 */
/* ------------------------------------------------------------------------- */
Cooler_Status_t Cooler_SetDuty(Cooler_t *dev, float percent)
{
    if ((dev == NULL) || !dev->initialized) return COOLER_ERR_NOT_INIT;

    if (percent != percent) {                 /* NaN: ante la duda, ventilador al maximo */
        (void)Cooler_SafeState(dev);
        return COOLER_ERR_PARAM;
    }
    if (percent < 0.0f)   percent = 0.0f;
    if (percent > 100.0f) percent = 100.0f;
    if ((percent > 0.0f) && (percent < dev->min_duty)) percent = dev->min_duty;

    bool was_off = (dev->target <= 0.0f);     /* estaba apagado antes de este pedido */
    dev->target = percent;

    if (percent <= 0.0f) {                    /* apagar cancela cualquier arranque asistido */
        dev->kicking = false;
        apply(dev, 0.0f);
    } else if (dev->kicking) {                /* ya en arranque asistido */
        if (percent >= 100.0f) {              /* pedir 100 % lo termina: ya esta al maximo */
            dev->kicking = false;
            apply(dev, 100.0f);
        }
        /* si no, el 100 % sigue aplicado y Cooler_Process() pasa al nuevo duty al terminar */
    } else if ((dev->kick_ms > 0U) && was_off && (percent < 100.0f)) {
        dev->kicking    = true;               /* de apagado a encendido: primero 100 % */
        dev->kick_start = HAL_GetTick();
        apply(dev, 100.0f);
    } else {
        apply(dev, percent);
    }
    return COOLER_OK;
}

/*
 * Cooler_SafeState: lleva el ventilador al 100 % ignorando el duty minimo.
 * Solo exige que dev y su timer existan (no que initialized sea true), para poder usarla tambien
 * ante una falla de inicializacion. Si el PWM habia quedado detenido, lo reinicia.
 */
/* ------------------------------------------------------------------------- */
Cooler_Status_t Cooler_SafeState(Cooler_t *dev)
{
    if ((dev == NULL) || (dev->htim == NULL)) return COOLER_ERR_NOT_INIT;

    dev->kicking = false;
    dev->target  = 100.0f;
    apply(dev, 100.0f);
    if (!is_running(dev)) return restart(dev);        /* el PWM habia quedado detenido */
    return COOLER_OK;
}

/*
 * Cooler_Process: termina el arranque asistido cuando se cumple el tiempo.
 * Se llama en cada vuelta del lazo (desde Bringup_Service). La resta sin signo hace que
 * funcione bien aunque el contador de milisegundos de la HAL desborde.
 */
/* ------------------------------------------------------------------------- */
void Cooler_Process(Cooler_t *dev)
{
    if ((dev == NULL) || !dev->initialized || !dev->kicking) return;

    if ((uint32_t)(HAL_GetTick() - dev->kick_start) >= dev->kick_ms) {
        dev->kicking = false;
        apply(dev, dev->target);          /* pasa del 100 % inicial al duty que se habia pedido */
    }
}

/* Configura la duracion del arranque asistido en milisegundos (0 lo desactiva) */
void Cooler_SetKickStart(Cooler_t *dev, uint32_t ms)
{
    if (dev == NULL) return;
    dev->kick_ms = ms;
}

/* true mientras el ventilador esta al 100 % por el arranque asistido */
bool Cooler_IsKicking(const Cooler_t *dev)
{
    return (dev != NULL) && dev->kicking;
}

/*
 * Cooler_SetFrequency: cambia la frecuencia del PWM sin detenerlo.
 *
 * Calculo: cuentas por periodo = reloj del timer / frecuencia. Si ese numero no entra en el
 * ARR de 16 bits, se usa el prescaler PSC para dividirlo.
 *   Ejemplo: timer a 90 MHz y 50 Hz -> 1.800.000 cuentas -> PSC = 27, ARR = 64284.
 *   Frecuencia real = 90 MHz / (28 x 64285) = 50,0006 Hz.
 * Se rechaza una frecuencia con menos de 100 cuentas por periodo (resolucion de duty menor a 1 %).
 * Despues de cambiar ARR hay que recalcular el CCR (por eso se vuelve a llamar a apply()) y se
 * genera un evento de actualizacion para que PSC, ARR y CCR se carguen al instante en lugar de
 * esperar al fin del periodo actual (que a frecuencias bajas puede ser largo).
 */
/* ------------------------------------------------------------------------- */
Cooler_Status_t Cooler_SetFrequency(Cooler_t *dev, uint32_t hz)
{
    if ((dev == NULL) || !dev->initialized) return COOLER_ERR_NOT_INIT;
    if (hz == 0U) return COOLER_ERR_PARAM;

    uint32_t counts = timer_clock_hz(dev) / hz;          /* ciclos de timer por periodo */
    if (counts < 100U) return COOLER_ERR_PARAM;          /* menos de 100 pasos de resolucion */

    uint32_t psc = (counts - 1U) / 65536U;               /* para que ARR entre en 16 bits */
    uint32_t arr = (counts / (psc + 1U)) - 1U;

    TIM_HandleTypeDef *h = dev->htim;
    h->Instance->PSC = psc;
    h->Instance->ARR = arr;
    /* Se actualiza tambien la copia del handle de la HAL para que no quede desincronizada */
    h->Init.Prescaler = psc;
    h->Init.Period    = arr;

    apply(dev, dev->duty);                               /* el CCR depende de ARR */
    (void)HAL_TIM_GenerateEvent(h, TIM_EVENTSOURCE_UPDATE);   /* carga PSC, ARR y CCR ya */
    return COOLER_OK;
}

/* Frecuencia actual del PWM, leida de los registros: reloj del timer / ((PSC + 1) x (ARR + 1)) */
uint32_t Cooler_GetFrequency(const Cooler_t *dev)
{
    if ((dev == NULL) || !dev->initialized) return 0U;

    uint32_t div = (dev->htim->Instance->PSC + 1U) * (__HAL_TIM_GET_AUTORELOAD(dev->htim) + 1U);
    return (div != 0U) ? (timer_clock_hz(dev) / div) : 0U;
}

/* Fija el duty minimo cuando el ventilador esta encendido. Un valor invalido (NaN o negativo) se
 * toma como 0; uno mayor que 100, como 100. La comparacion esta escrita con ! para que NaN tambien
 * caiga en la rama de 0. */
void Cooler_SetMinDuty(Cooler_t *dev, float percent)
{
    if (dev == NULL) return;
    if (!(percent >= 0.0f)) percent = 0.0f;
    if (percent > 100.0f)   percent = 100.0f;
    dev->min_duty = percent;
}

/* Devuelve el ultimo duty PEDIDO (target), no el aplicado: durante el arranque asistido el
 * ventilador esta al 100 % pero aca se informa el valor al que pasara. Solo devuelve 100 de
 * respaldo si dev es NULL. */
float Cooler_GetDuty(const Cooler_t *dev)
{
    return (dev != NULL) ? dev->target : 100.0f;
}

/*
 * Cooler_SelfCheck: comprueba que el PWM siga como se configuro. Se llama una vez por ciclo.
 * Detecta dos cosas:
 *   1. El timer o el canal estan detenidos, o ARR vale 0.
 *   2. El registro CCR no coincide con el valor que corresponde al duty aplicado (por ejemplo
 *      si se corrompio por una interferencia o un error de programa).
 * Usa dev->duty (lo aplicado) y no target, para que no de falso error durante el arranque asistido.
 */
/* ------------------------------------------------------------------------- */
Cooler_Status_t Cooler_SelfCheck(Cooler_t *dev)
{
    if ((dev == NULL) || !dev->initialized) return COOLER_ERR_NOT_INIT;

    if (!is_running(dev) || (__HAL_TIM_GET_AUTORELOAD(dev->htim) == 0U)) return COOLER_ERR_TIMER;
    if (__HAL_TIM_GET_COMPARE(dev->htim, dev->channel) != duty_to_ccr(dev, dev->duty)) return COOLER_ERR_TIMER;

    return COOLER_OK;
}

/* Devuelve un texto legible del codigo de estado, para mostrar por consola. Nunca devuelve NULL. */
const char *Cooler_StatusToString(Cooler_Status_t status)
{
    switch (status) {
    case COOLER_OK:           return "OK";
    case COOLER_ERR_PARAM:    return "valor fuera de rango o configuracion invalida";
    case COOLER_ERR_NOT_INIT: return "sin inicializar";
    case COOLER_ERR_HAL:      return "la HAL no pudo arrancar el PWM";
    case COOLER_ERR_TIMER:    return "timer o canal detenidos / registro alterado";
    default:                  return "desconocido";
    }
}
