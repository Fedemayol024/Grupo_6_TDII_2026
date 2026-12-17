/**
 * @file task_mic.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación del medidor de ruido: procesamiento de ventanas de muestras del ADC y cálculo de dB.
 * @details Recibe del DMA ventanas de 500 muestras (50 ms), calcula su media y su potencia (varianza),
 *          las promedia en modo rápido y lento, las convierte a decibeles y publica el nivel en los datos
 *          compartidos. Detecta señal ausente o pegada a un extremo y el corte del muestreo. Todo el
 *          archivo se compila solo si MIC_ENABLE vale 1.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Camino de los datos
 *  -------------------
 *      TIM2 (10 kHz) dispara cada conversion del ADC1
 *        -> el DMA guarda cada muestra en s_buf, un buffer circular de 2 ventanas
 *        -> al llenar la primera mitad / la segunda, el DMA avisa (Mic_DmaHalfCplt / Mic_DmaCplt)
 *           y esas funciones solo levantan una bandera (s_half / s_full)
 *        -> Mic_Poll(), en el lazo principal, ve la bandera y procesa esa mitad con process()
 *
 *  Asi las muestras nunca pasan por la CPU una por una, y el procesamiento ocurre fuera de la
 *  interrupcion.
 *
 *  Que calcula process() por ventana
 *  ---------------------------------
 *    1. Suma, suma de cuadrados, minimo y maximo de las 500 muestras.
 *    2. Media y varianza. La varianza es la potencia de la parte alterna de la senal (el ruido):
 *       restar la media equivale a quitar la continua del microfono. Se calcula en enteros con
 *       (N * suma(x^2) - suma(x)^2) / N^2, que es exacta y no pierde precision.
 *    3. Si la media esta fuera de [MIC_MEAN_MIN, MIC_MEAN_MAX], la ventana es "mala": la senal esta
 *       pegada a un extremo o el sensor esta desconectado.
 *    4. Si es buena, actualiza dos promedios de potencia con un filtro de un polo:
 *         rapido: constante de 125 ms (ALPHA_FAST)    lento: constante de 1 s (ALPHA_SLOW)
 *    5. Convierte a dB: 10 * log10(potencia) + offset de calibracion. El valor publicado es el rapido.
 *
 *  Validez
 *  -------
 *    - BAD_WIN_MAX (4) ventanas malas seguidas invalidan el sensor.
 *    - Si pasan STALL_MS (500 ms) sin ventana nueva, el DMA o el timer se detuvieron: se invalida.
 *    - Al invalidar se borra SENS_MIC, se marca DEG_MIC y se reporta E_MIC una sola vez.
 *    - Con la primera ventana buena el sensor vuelve a ser valido.
 *
 *  Calibracion
 *  -----------
 *  Sin calibrar el resultado son dB relativos (offset 30 dB). Mic_Calibrate() recibe el valor de un
 *  sonometro de referencia y ajusta el offset para que el nivel actual coincida.
 * ============================================================================
 */


#include "task_mic.h"

#if MIC_ENABLE

#include "shared_data.h"
#include "error_mgr.h"
#include "time_service.h"
#include "fmt_util.h"
#include <math.h>
#include <stdio.h>

/* Constantes del procesamiento:
 *   ALPHA_FAST / ALPHA_SLOW  coeficientes del filtro para constantes de 125 ms y 1 s con una ventana
 *                            de 50 ms: alfa = 1 - exp(-50 ms / constante)
 *   VAR_MIN                  piso de la potencia, para no tomar el logaritmo de cero
 *   BAD_WIN_MAX              ventanas malas seguidas para invalidar el sensor
 *   STALL_MS                 tiempo sin ventanas nuevas que indica que el muestreo se detuvo */
#define ALPHA_FAST   0.33f     /* 1 - exp(-50 ms / 125 ms) */
#define ALPHA_SLOW   0.049f    /* 1 - exp(-50 ms / 1000 ms) */
#define VAR_MIN      0.25f     /* piso: medio paso de ADC de ruido de cuantizacion */
#define BAD_WIN_MAX  4U        /* ventanas malas seguidas para declarar el sensor invalido */
#define STALL_MS     500U      /* sin ventanas nuevas durante este tiempo = DMA o timer detenidos */

/* Buffer del DMA: dos ventanas seguidas. Las banderas s_half y s_full las escribe la interrupcion del
 * DMA (por eso son volatile) y las borra Mic_Poll. s_overruns cuenta las veces que el lazo tardo mas
 * de una ventana en atender. */
static uint16_t          s_buf[2U * MIC_WIN];
static volatile bool     s_half;
static volatile bool     s_full;
static volatile uint32_t s_overruns;

/* Estado del medidor:
 *   s_ready      el muestreo arranco bien
 *   s_valid      la senal es valida ahora
 *   s_last_win   instante de la ultima ventana procesada (para detectar que se detuvo el muestreo)
 *   s_windows    cantidad de ventanas procesadas
 *   s_bad        ventanas malas seguidas
 *   s_pf, s_ps   potencia rapida y lenta, en cuentas^2
 *   s_have_p     ya hay una primera potencia con la que arrancar los filtros
 *   s_offset     offset de calibracion, en dB
 *   s_mean, s_rms, s_min, s_max   valores de la ultima ventana (para el informe por consola)
 *   s_db_fast, s_db_slow          niveles actuales en dB */
static bool     s_ready;
static bool     s_valid;
static uint32_t s_last_win;
static uint32_t s_windows;
static uint8_t  s_bad;
static float    s_pf, s_ps;            /* potencia rapida y lenta (cuentas^2) */
static bool     s_have_p;
static float    s_offset = MIC_CAL_OFFSET_DB;
static float    s_mean, s_rms;
static uint16_t s_min, s_max;
static float    s_db_fast, s_db_slow;

/* ADC del microfono: las rutinas del DMA lo usan para ignorar los avisos de otros ADC */
static ADC_HandleTypeDef *s_hadc;

/* ---- to_db ----
 * Convierte una potencia (cuentas^2) a decibeles con el offset de calibracion. La potencia se
 * limita a VAR_MIN y el resultado no baja de 0 dB. */
static float to_db(float p)
{
    if (p < VAR_MIN) p = VAR_MIN;
    float db = (10.0f * log10f(p)) + s_offset;
    return (db < 0.0f) ? 0.0f : db;
}

/* ---- set_valid ----
 * Cambia el estado de validez del microfono y lo refleja en los datos compartidos (SENS_MIC y
 * DEG_MIC). Al pasar de valido a no valido reporta E_MIC, una sola vez. */
static void set_valid(bool ok)
{
    SharedData_t *d = Data_Edit();
    if (ok) {
        d->valid_mask    |= SENS_MIC;
        d->degraded_mask &= ~DEG_MIC;
    } else {
        d->valid_mask    &= ~SENS_MIC;
        d->degraded_mask |= DEG_MIC;
        if (s_valid) Error_Report(E_MIC, SEV_NONCRITICAL, SENS_MIC);
    }
    s_valid = ok;
}

/* ---- process ----
 * Procesa una ventana de MIC_WIN muestras; ver la descripcion general. Una ventana mala no
 * actualiza los dB y, tras BAD_WIN_MAX seguidas, invalida el sensor. */
static void process(const uint16_t *p)
{
    uint32_t sum = 0U;
    uint64_t sq  = 0U;
    uint16_t mn = 0xFFFFU, mx = 0U;

    for (uint32_t i = 0U; i < MIC_WIN; i++) {
        uint32_t v = p[i];
        sum += v;
        sq  += (uint64_t)v * v;
        if (v < mn) mn = (uint16_t)v;
        if (v > mx) mx = (uint16_t)v;
    }
    /* varianza exacta en enteros: (N*sum(x^2) - sum(x)^2) / N^2 */
    uint64_t num = (sq * MIC_WIN) - ((uint64_t)sum * sum);
    float var  = (float)num / ((float)MIC_WIN * (float)MIC_WIN);
    float mean = (float)sum / (float)MIC_WIN;

    s_mean = mean;
    s_min  = mn;
    s_max  = mx;
    s_rms  = sqrtf(var);
    s_windows++;
    s_last_win = HAL_GetTick();

    /* Ventana mala: la media pegada a un extremo indica sensor desconectado o saturado */
    if ((mean < (float)MIC_MEAN_MIN) || (mean > (float)MIC_MEAN_MAX)) {
        if (s_bad < 255U) s_bad++;
        if ((s_bad >= BAD_WIN_MAX) && s_valid) set_valid(false);
        return;
    }
    s_bad = 0U;

    /* Filtros de potencia: el primero arranca directo con la primera ventana, los siguientes la promedian */
    if (var < VAR_MIN) var = VAR_MIN;
    if (!s_have_p) {
        s_pf = var;
        s_ps = var;
        s_have_p = true;
    } else {
        s_pf += ALPHA_FAST * (var - s_pf);
        s_ps += ALPHA_SLOW * (var - s_ps);
    }
    s_db_fast = to_db(s_pf);
    s_db_slow = to_db(s_ps);

    /* Se publica el nivel rapido. Mientras el sensor esta invalido noise_db conserva el ultimo valor */
    Data_Edit()->noise_db = s_db_fast;
    if (!s_valid) set_valid(true);
}

/* ------------------------------------------------------------------------- */
/* ---- Mic_Init ----
 * Verifica que la configuracion de CubeMX sea la que el modulo necesita y arranca el muestreo.
 * Cada verificacion que falla imprime que hay que cambiar en CubeMX y termina en "fail": disparo
 * externo del ADC por el timer, DMA en modo continuo y circular de 16 bits, tiempo de muestreo
 * suficiente (solo avisa) y TRGO del timer por Update. Despues arranca el ADC con DMA y el timer. */
bool Mic_Init(ADC_HandleTypeDef *hadc, TIM_HandleTypeDef *htim)
{
    s_ready = false;
    s_hadc  = hadc;
    if ((hadc == NULL) || (htim == NULL)) return false;

    if ((hadc->Instance->CR2 & ADC_CR2_EXTEN) == 0U) {
        printf("[MIC] ADC1 no esta disparado por timer: en CubeMX poner External Trigger = Timer 2 TRGO\r\n");
        goto fail;
    }
    if ((hadc->Instance->CR2 & ADC_CR2_DDS) == 0U) {
        printf("[MIC] ADC1 con DMA Continuous Requests = DISABLE: el DMA se detiene tras el primer buffer. Ponerlo en ENABLE\r\n");
        goto fail;
    }
    if ((hadc->DMA_Handle == NULL) || (hadc->DMA_Handle->Init.Mode != DMA_CIRCULAR) ||
        (hadc->DMA_Handle->Init.PeriphDataAlignment != DMA_PDATAALIGN_HALFWORD) ||
        (hadc->DMA_Handle->Init.MemDataAlignment != DMA_MDATAALIGN_HALFWORD)) {
        printf("[MIC] DMA de ADC1: debe ser modo Circular y ancho Half Word (periferico y memoria)\r\n");
        goto fail;
    }
    if (((hadc->Instance->SMPR2 >> 9) & 0x7U) < 3U) {        /* canal 3: bits 11:9 de SMPR2 */
        printf("[MIC] aviso: tiempo de muestreo del canal 3 corto (< 56 ciclos); el KY-038 tiene impedancia alta, usar 84 ciclos\r\n");
    }
    if ((htim->Instance->CR2 & TIM_CR2_MMS) != TIM_TRGO_UPDATE) {
        printf("[MIC] TIM2 no genera TRGO por Update: en CubeMX poner Trigger Event Selection = Update Event\r\n");
        goto fail;
    }
    if (HAL_ADC_Start_DMA(hadc, (uint32_t *)s_buf, 2U * MIC_WIN) != HAL_OK) {
        printf("[MIC] no arranca el ADC con DMA\r\n");
        goto fail;
    }
    if (HAL_TIM_Base_Start(htim) != HAL_OK) {
        printf("[MIC] no arranca TIM2\r\n");
        (void)HAL_ADC_Stop_DMA(hadc);
        goto fail;
    }

    s_last_win = HAL_GetTick();
    s_ready = true;
    printf("[MIC] muestreo a %lu Hz, ventana %lu ms\r\n",
           (unsigned long)MIC_FS_HZ, (unsigned long)((MIC_WIN * 1000U) / MIC_FS_HZ));
    return true;

/* Cualquier falla de arranque termina aqui: se reporta, se marca el microfono como omitido
 * (DEG_MIC) y se devuelve false. El resto del sistema sigue sin el medidor. */
fail:
    Error_Report(E_INIT_PERIPH, SEV_NONCRITICAL, SENS_MIC);
    Data_Edit()->degraded_mask |= DEG_MIC;
    return false;
}

/* ---- Mic_Poll ----
 * Se llama en cada vuelta del lazo principal. Procesa la mitad del buffer que el DMA haya terminado y
 * vigila que sigan llegando ventanas: si pasan STALL_MS sin ninguna, invalida el sensor. */
void Mic_Poll(void)
{
    if (!s_ready) return;

    if (s_half && s_full) s_overruns++;       /* el lazo tardo mas de una ventana: se pierde la mas vieja */

    if (s_half) {
        s_half = false;
        process(&s_buf[0]);
    }
    if (s_full) {
        s_full = false;
        process(&s_buf[MIC_WIN]);
    }

    if (s_valid && Tick_Elapsed(s_last_win, STALL_MS)) set_valid(false);
}

/* ---- Mic_DmaHalfCplt / Mic_DmaCplt ----
 * Los llama bsp_callbacks.c desde la interrupcion del DMA. Solo levantan una bandera, y solo si el
 * aviso es del ADC del microfono. */
void Mic_DmaHalfCplt(ADC_HandleTypeDef *hadc)
{
    if (hadc == s_hadc) s_half = true;
}

void Mic_DmaCplt(ADC_HandleTypeDef *hadc)
{
    if (hadc == s_hadc) s_full = true;
}

/* ---- Mic_Calibrate ----
 * Ajusta el offset para que el nivel rapido actual valga ref_db. Devuelve false si todavia no hay
 * ninguna medida con la cual calibrar. */
bool Mic_Calibrate(float ref_db)
{
    if (!s_have_p) return false;
    float p = (s_pf < VAR_MIN) ? VAR_MIN : s_pf;
    s_offset = ref_db - (10.0f * log10f(p));
    s_db_fast = to_db(s_pf);
    s_db_slow = to_db(s_ps);
    return true;
}

/* Devuelve el offset de calibracion vigente, en dB */
float Mic_GetOffset(void) { return s_offset; }

/* ---- Mic_PrintStatus ----
 * Imprime una linea con el estado: validez, media y rms en cuentas, minimo y maximo, niveles rapido
 * y lento en dB, offset, cantidad de ventanas y overruns. */
void Mic_PrintStatus(void)
{
    char mean[12], rms[12], dbf[12], dbs[12], off[12];
    Fmt_Fixed(mean, sizeof mean, s_mean,    true, 0, "");
    Fmt_Fixed(rms,  sizeof rms,  s_rms,     true, 1, "");
    Fmt_Fixed(dbf,  sizeof dbf,  s_db_fast, s_have_p, 1, "--");
    Fmt_Fixed(dbs,  sizeof dbs,  s_db_slow, s_have_p, 1, "--");
    Fmt_Fixed(off,  sizeof off,  s_offset,  true, 1, "");
    printf("[MIC] %s media=%s rms=%s cuentas min=%u max=%u | dB rapido=%s lento=%s | offset=%s | ventanas=%lu overruns=%lu\r\n",
           s_valid ? "OK" : "SIN SENAL", mean, rms, (unsigned)s_min, (unsigned)s_max, dbf, dbs, off,
           (unsigned long)s_windows, (unsigned long)s_overruns);
}

#endif /* MIC_ENABLE */
