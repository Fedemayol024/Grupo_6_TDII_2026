/**
 * @file task_acq.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación de la tarea de ADQUISICIÓN: lectura, validación y reintento de los sensores.
 * @details Maneja el DS3231 (RTC), el HTU21, el BMP180, el BH1750 y, si está habilitado, el DS18B20.
 *          Cada sensor se mide en dos fases (disparar y, un ciclo después, leer) para no esperar nunca
 *          dentro del lazo principal, valida el resultado contra rangos físicos, lo guarda en los datos
 *          compartidos y lleva la cuenta de fallas para degradarlo y reintentarlo.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Dos puntos de entrada, con ritmos distintos
 *  -------------------------------------------
 *    Acq_Poll()      en CADA vuelta del lazo principal. Solo avanza las maquinas de estado de los
 *                    drivers HTU21 y BMP180 (que hablan por I2C sin esperar) y levanta banderas:
 *                    "hay dato nuevo" o "error de CRC".
 *    Task_Acquire()  una vez por segundo (estado ADQUISICION de la MEF). Lee esas banderas, valida
 *                    y actualiza los datos compartidos.
 *
 *  Medicion en dos fases (nunca se espera)
 *  ---------------------------------------
 *  Un sensor tarda varios milisegundos en medir. En vez de esperar, cada ciclo hace dos cosas:
 *
 *      ciclo N    : FASE 2 -> dispara la medicion          (armed = true)
 *      ciclo N+1  : FASE 1 -> toma el resultado, lo valida y luego dispara la siguiente
 *
 *  Por eso el dato publicado siempre tiene un ciclo (un segundo) de antiguedad, y a cambio la
 *  tarea nunca bloquea. La bandera "armed" indica que hay una medicion en curso para evaluar.
 *
 *  Que le pasa a un sensor que falla
 *  ---------------------------------
 *    1. Cada ciclo sin dato valido suma una falla y se reporta el error (E_SENS_TIMEOUT, E_SENS_RANGE
 *       o E_SENS_CRC, siempre no criticos).
 *    2. Con ACQ_FAIL_LIMIT (3) fallas seguidas se borra su bit de valid_mask y el sensor pasa a
 *       "offline".
 *    3. Un sensor offline se reintenta (se vuelve a inicializar) cada ACQ_RETRY_MS (10 s). Un solo
 *       reintento por ciclo, para acotar el tiempo si el bus esta colgado.
 *    4. Un dato valido pone las fallas en cero y vuelve a levantar el bit.
 *
 *  Sospecha sobre el bus
 *  ---------------------
 *  Si en un mismo ciclo fallan dos o mas dispositivos de comunicacion, se sospecha del bus I2C y no
 *  de los sensores: se reporta E_I2C_BUS, se intenta recuperar el bus y se obliga a reiniciar el
 *  HTU21 y el BMP180 (sus maquinas de estado pudieron quedar a medias).
 *
 *  Contenido del archivo
 *  ---------------------
 *    1. Parametros y rangos fisicos aceptados
 *    2. Estado (un sens_t por dispositivo y banderas)
 *    3. Auxiliares comunes (rango, reintento, resultado)
 *    4. DS3231, HTU21, BMP180, BH1750 y DS18B20 (opcional)
 *    5. API publica (Acq_Init, Acq_Poll, Task_Acquire)
 * ============================================================================
 */

#include "task_acq.h"
#include "shared_data.h"
#include "error_mgr.h"
#include "time_service.h"
#include "bus_i2c.h"
#include <htu2x_STM32.h>
#include <bh1750_STM32.h>
#include <bmp180_STM32.h>
#if ACQ_USE_DS18B20
#include <ds18b20_STM32.h>
#include <math.h>
#endif
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Parametros                                                                */
/* ------------------------------------------------------------------------- */
#define ACQ_FAIL_LIMIT    3U        /* ciclos seguidos sin dato para marcar el sensor como no valido */
#define ACQ_RETRY_MS      10000U    /* reintento de init de un sensor degradado */
#define ACQ_BH_MAX_SKIP   3U        /* ciclos que se espera "medicion lista" antes de leer igual */

/* Rangos fisicos aceptados */
#define HTU_T_MIN   (-40.0f)
#define HTU_T_MAX   (125.0f)
#define HTU_RH_MIN  (-6.0f)         /* la formula del HTU21 puede dar un poco fuera de 0..100 */
#define HTU_RH_MAX  (118.0f)
#define BMP_T_MIN   (-40.0f)
#define BMP_T_MAX   (85.0f)
#define BMP_P_MIN   (300.0f)        /* hPa */
#define BMP_P_MAX   (1100.0f)
#define BH_LUX_MIN  (0.0f)
#define BH_LUX_MAX  (120000.0f)     /* con MTreg bajo el sensor supera 65535 */
#define DS_T_MIN    (-55.0f)
#define DS_T_MAX    (125.0f)

/* ------------------------------------------------------------------------- */
/* Estado                                                                    */
/* ------------------------------------------------------------------------- */
/* Estado de cada dispositivo. Hay una copia por sensor (s_rtc, s_htu, s_bmp, s_bh y, si esta
 * habilitado, s_ds). Ciclo de vida: online=true mientras responde; si falla ACQ_FAIL_LIMIT ciclos
 * seguidos pasa a offline y se reintenta cada ACQ_RETRY_MS. */
typedef struct {
    bool     online;      /* driver inicializado y respondiendo */
    bool     armed;       /* hay una medicion en curso cuyo resultado se evalua en el ciclo siguiente */
    uint8_t  fails;       /* ciclos consecutivos sin dato valido */
    uint32_t last_try;    /* ultimo intento de init */
} sens_t;

/* Bus I2C recibido en Acq_Init; lo usan todos los drivers y la recuperacion del bus */
static I2C_HandleTypeDef *s_hi2c;

/* Un estado por dispositivo */
static sens_t s_rtc, s_htu, s_bmp, s_bh;
/* s_rtc_trusted: la hora del DS3231 es confiable (el oscilador no se detuvo desde la ultima vez que
 * se ajusto). s_rtc_osf_reported: ya se aviso E_RTC_INVALID, para no repetirlo en cada ciclo. */
static bool   s_rtc_trusted;
static bool   s_rtc_osf_reported;

/* Manejadores de los drivers que los necesitan, y contador de ciclos que el BH1750 espera su medicion */
static BMP180_Handle_t s_bmp_dev;
static BH1750_Handle_t s_bh_dev;
static uint8_t         s_bh_skip;

/* Banderas que escribe Acq_Poll() cuando el driver termina una medicion (dato nuevo o CRC malo) y
 * que Task_Acquire() consume y borra en el ciclo siguiente */
static bool s_htu_new, s_htu_crc;     /* eventos de HTU2X_Process() desde el ultimo ciclo */
static bool s_bmp_new;

/* Contadores del ciclo en curso (se ponen a cero al empezar Task_Acquire). s_i2c_err_cycle cuenta
 * los dispositivos que fallaron por comunicacion: con 2 o mas se sospecha del bus. */
static uint8_t s_i2c_err_cycle;       /* fallas de comunicacion I2C en este ciclo */
static bool    s_retry_used;          /* ya se hizo un reintento de init en este ciclo */

#if ACQ_USE_DS18B20
/* Recursos del 1-Wire: estructura del driver, pin de datos y timer con tick de 1 us */
static DS18B20_NameTypedef s_ow;
static GPIO_TypeDef       *s_ow_port;
static uint16_t            s_ow_pin;
static TIM_HandleTypeDef  *s_ow_tim;
static sens_t              s_ds;
#endif

/* ------------------------------------------------------------------------- */
/* Auxiliares                                                                */
/* ------------------------------------------------------------------------- */
/* ---- in_range ----
 * Devuelve true si lo <= v <= hi. Si v es NaN las dos comparaciones dan false, por lo que un NaN
 * siempre se rechaza (no hace falta preguntar por NaN aparte). */
static bool in_range(float v, float lo, float hi)   /* NaN da false */
{
    return (v >= lo) && (v <= hi);
}

/* ---- retry_due ----
 * Responde si ya toca reintentar la inicializacion de un sensor que esta offline: devuelve true
 * cuando el sensor no esta online, pasaron ACQ_RETRY_MS desde el ultimo intento y todavia no se
 * hizo otro reintento en este ciclo. Al devolver true marca el reintento como usado. */
/* Un solo reintento de init por ciclo: con el bus colgado cada intento puede costar ~25 ms
 * (la HAL espera el flag BUSY), y asi el peor caso queda acotado. */
static bool retry_due(const sens_t *s)
{
    if (s_retry_used) return false;
    if (s->online || !Tick_Elapsed(s->last_try, ACQ_RETRY_MS)) return false;
    s_retry_used = true;
    return true;
}

/* Fuerza un nuevo init en el proximo ciclo */
static void force_retry(sens_t *s)
{
    s->online   = false;
    s->armed    = false;
    /* Se atrasa last_try para que Tick_Elapsed() de true ya en el proximo ciclo, sin esperar los 10 s */
    s->last_try = HAL_GetTick() - ACQ_RETRY_MS;
}

/* ---- sens_result ----
 * Se llama una vez por sensor y por ciclo cuando hubo una evaluacion. Con dato valido borra las
 * fallas y levanta el bit en valid_mask. Sin dato suma una falla; al llegar a ACQ_FAIL_LIMIT borra
 * el bit y, si el sensor estaba online, lo pasa a offline y avisa por consola. Mientras no llegue al
 * limite el bit sigue levantado y el dato publicado es el ultimo valido (puede tener hasta 3 s). */
/* Registra el resultado del ciclo de un sensor y actualiza valid_mask */
static void sens_result(SharedData_t *d, sens_t *s, uint32_t bit, bool ok)
{
    if (ok) {
        s->fails = 0U;
        d->valid_mask |= bit;
        return;
    }

    /* El contador se satura en 255 para que no de la vuelta (es uint8_t) */
    if (s->fails < 255U) s->fails++;

    if (s->fails >= ACQ_FAIL_LIMIT) {
        d->valid_mask &= ~bit;
        if (s->online) {
            s->online   = false;
            s->armed    = false;
            s->last_try = HAL_GetTick();
            printf("[ACQ] %s sin respuesta: degradado, reintento cada %lu s\r\n",
                   Data_SensorName(bit), (unsigned long)(ACQ_RETRY_MS / 1000U));
        }
    }
}

/* ------------------------------------------------------------------------- */
/* DS3231                                                                    */
/* ------------------------------------------------------------------------- */
/* ---- rtc_cache_now ----
 * Lee la hora del DS3231 y se la pasa al servicio de hora del sistema (Time_SetNow), indicando si es
 * confiable. Si la lectura falla no hace nada. */
static void rtc_cache_now(void)
{
    DS3231_Time t;
    if (DS3231_ReadTime(&t) == DS3231_OK) Time_SetNow(&t, s_rtc_trusted);
}

/* ---- rtc_init ----
 * Inicializa el DS3231 y pregunta si su oscilador se detuvo alguna vez (bandera OSF). Si se detuvo,
 * la hora no es confiable (s_rtc_trusted = false), pero el dispositivo se considera online porque
 * responde. Devuelve false si no contesta por I2C. */
static bool rtc_init(void)
{
    bool halted = false;
    s_rtc.last_try = HAL_GetTick();

    if (DS3231_Init(s_hi2c) != DS3231_OK) return false;
    if (DS3231_CheckClockHalted(&halted) != DS3231_OK) return false;

    s_rtc_trusted = !halted;
    s_rtc.online  = true;
    s_rtc.fails   = 0U;
    rtc_cache_now();
    return true;
}

/* ---- Acq_RtcSet ----
 * Escribe una hora nueva en el DS3231 y vuelve a comprobar OSF: al escribir la hora el oscilador
 * queda corriendo y la bandera se limpia, por lo que la hora pasa a ser confiable. La llaman el
 * arranque (hora de compilacion), el menu de la pantalla y el comando TIME= del protocolo.
 * Devuelve true solo si la escritura salio bien y la hora quedo confiable. */
bool Acq_RtcSet(const DS3231_Time *t)
{
    bool halted = true;

    if (DS3231_WriteTime(t) != DS3231_OK) return false;
    if (DS3231_CheckClockHalted(&halted) != DS3231_OK) return false;

    s_rtc_trusted      = !halted;
    s_rtc_osf_reported = false;
    s_rtc.online       = true;
    s_rtc.fails        = 0U;
    rtc_cache_now();
    return s_rtc_trusted;
}

/* ---- rtc_cycle ----
 * Paso del RTC en cada ciclo. Offline: marca la hora como no valida, anota DEG_RTC y reintenta.
 * Online: lee la hora; si es confiable la publica como valida y, si no lo es, avisa una sola vez
 * E_RTC_INVALID. Una hora no confiable se publica igual (timestamp) pero con time_valid=false y
 * sin bit SENS_RTC, de modo que el resto del sistema sepa que no puede fiarse de ella. */
static void rtc_cycle(SharedData_t *d)
{
    if (!s_rtc.online) {
        d->time_valid     = false;
        d->valid_mask    &= ~SENS_RTC;
        d->degraded_mask |= DEG_RTC;
        Time_SetNow(NULL, false);
        if (retry_due(&s_rtc) && rtc_init()) printf("[ACQ] DS3231 recuperado\r\n");
        return;
    }

    DS3231_Time t;
    bool ok = (DS3231_ReadTime(&t) == DS3231_OK);

    if (ok) {
        d->timestamp  = t;
        d->time_valid = s_rtc_trusted;
        Time_SetNow(&t, s_rtc_trusted);
        if (!s_rtc_trusted && !s_rtc_osf_reported) {
            Error_Report(E_RTC_INVALID, SEV_NONCRITICAL, SENS_RTC);
            s_rtc_osf_reported = true;
        }
    } else {
        s_i2c_err_cycle++;
        Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_RTC);
    }

    /* Cuenta la lectura para el limite de fallas. Si leyo bien pero la hora no es confiable, mas abajo se
     * vuelve a borrar el bit: leer bien no basta, tiene que ser confiable. */
    sens_result(d, &s_rtc, SENS_RTC, ok);

    if (ok && s_rtc_trusted) {
        d->degraded_mask &= ~DEG_RTC;
    } else {
        d->valid_mask    &= ~SENS_RTC;
        d->degraded_mask |= DEG_RTC;
    }
}

/* ------------------------------------------------------------------------- */
/* HTU21 (temperatura y humedad)                                             */
/* ------------------------------------------------------------------------- */
/* ---- htu_init ----
 * Inicializa el HTU21 y deja su maquina de lectura en limpio (sin medicion en curso ni banderas
 * viejas). Devuelve false si no responde. */
static bool htu_init(void)
{
    s_htu.last_try = HAL_GetTick();
    if (HTU2X_Init(s_hi2c) != HTU2X_OK) return false;

    s_htu.online = true;
    s_htu.armed  = false;
    s_htu.fails  = 0U;
    s_htu_new    = false;
    s_htu_crc    = false;
    return true;
}

/* ---- htu_cycle ----
 * Paso del HTU21 en cada ciclo, en dos fases. FASE 1 (solo si hay medicion en curso): si Acq_Poll
 * dejo un dato nuevo, se valida contra los rangos y se publica (la humedad se recorta a 0..100 %);
 * si hubo error de CRC se reporta E_SENS_CRC; si no llego nada se reporta E_SENS_TIMEOUT y se
 * cuenta como falla de comunicacion (suma a s_i2c_err_cycle). FASE 2: se dispara la medicion
 * siguiente. Si no se pudo ni disparar, tambien es falla de comunicacion. */
static void htu_cycle(SharedData_t *d)
{
    if (!s_htu.online) {
        if (retry_due(&s_htu) && htu_init()) printf("[ACQ] HTU21 recuperado\r\n");
        return;
    }

    bool evaluated = false;
    bool ok = false;

    /* FASE 1: evaluar la medicion disparada en el ciclo anterior */
    if (s_htu.armed) {
        float t = 0.0f, h = 0.0f;
        evaluated = true;

        if (s_htu_new && HTU2X_GetData(&t, &h)) {
            if (in_range(t, HTU_T_MIN, HTU_T_MAX) && in_range(h, HTU_RH_MIN, HTU_RH_MAX)) {
                d->temp_htu21 = t;
                d->humidity   = (h < 0.0f) ? 0.0f : ((h > 100.0f) ? 100.0f : h);
                ok = true;
            } else {
                Error_Report(E_SENS_RANGE, SEV_NONCRITICAL, SENS_HTU21);
            }
        } else if (s_htu_crc) {
            Error_Report(E_SENS_CRC, SEV_NONCRITICAL, SENS_HTU21);
        } else {
            s_i2c_err_cycle++;
            Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_HTU21);
        }
    }
    /* Las banderas se consumen: el proximo dato tiene que llegar de una medicion nueva */
    s_htu_new = false;
    s_htu_crc = false;

    /* Fase 2: disparar la medicion cuyo resultado se toma en el ciclo siguiente */
    HTU2X_Status_t st = HTU2X_StartMeasurement();
    s_htu.armed = (st == HTU2X_OK);
    if (!s_htu.armed && !evaluated) {
        evaluated = true;
        s_i2c_err_cycle++;
        Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_HTU21);
    }

    /* Solo se cuenta el ciclo si hubo algo que evaluar (el primer ciclo solo dispara) */
    if (evaluated) sens_result(d, &s_htu, SENS_HTU21, ok);
}

/* ------------------------------------------------------------------------- */
/* BMP180 (presion y temperatura)                                            */
/* ------------------------------------------------------------------------- */
/* ---- bmp_init ----
 * Inicializa el BMP180 (lee su tabla de calibracion) con el modo de mayor resolucion. Devuelve false
 * si no responde. */
static bool bmp_init(void)
{
    s_bmp.last_try = HAL_GetTick();
    if (BMP180_Init(&s_bmp_dev, s_hi2c, BMP180_MODE_HIGHRES) != BMP180_OK) return false;

    s_bmp.online = true;
    s_bmp.armed  = false;
    s_bmp.fails  = 0U;
    s_bmp_new    = false;
    return true;
}

/* ---- bmp_cycle ----
 * Igual que htu_cycle pero para presion y temperatura del BMP180. El driver entrega la presion en
 * pascales; aqui se convierte a hPa antes de validarla. No tiene error de CRC propio: cualquier
 * falta de dato se reporta como E_SENS_TIMEOUT. */
static void bmp_cycle(SharedData_t *d)
{
    if (!s_bmp.online) {
        if (retry_due(&s_bmp) && bmp_init()) printf("[ACQ] BMP180 recuperado\r\n");
        return;
    }

    bool evaluated = false;
    bool ok = false;

    /* FASE 1: evaluar la medicion disparada en el ciclo anterior */
    if (s_bmp.armed) {
        float t = 0.0f, p = 0.0f;
        evaluated = true;

        if (s_bmp_new && BMP180_GetData(&s_bmp_dev, &t, &p)) {
            float hpa = p / 100.0f;                    /* el driver entrega Pa */
            if (in_range(t, BMP_T_MIN, BMP_T_MAX) && in_range(hpa, BMP_P_MIN, BMP_P_MAX)) {
                d->temp_bmp180 = t;
                d->pressure    = hpa;
                ok = true;
            } else {
                Error_Report(E_SENS_RANGE, SEV_NONCRITICAL, SENS_BMP180);
            }
        } else {
            s_i2c_err_cycle++;
            Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_BMP180);
        }
    }
    s_bmp_new = false;

    /* FASE 2: disparar la medicion siguiente */
    BMP180_Status_t st = BMP180_StartMeasurement(&s_bmp_dev);
    s_bmp.armed = (st == BMP180_OK);
    if (!s_bmp.armed && !evaluated) {
        evaluated = true;
        s_i2c_err_cycle++;
        Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_BMP180);
    }

    if (evaluated) sens_result(d, &s_bmp, SENS_BMP180, ok);
}

/* ------------------------------------------------------------------------- */
/* BH1750 (luz)                                                              */
/* ------------------------------------------------------------------------- */
/* ---- bh_init ----
 * Inicializa el BH1750 en modo continuo de alta resolucion (direccion baja del sensor). Devuelve
 * false si no responde. */
static bool bh_init(void)
{
    s_bh.last_try = HAL_GetTick();
    if (BH1750_Init(&s_bh_dev, s_hi2c, BH1750_I2C_ADDR_LO, BH1750_CONTINUOUS_HIGH_RES_MODE) != BH1750_OK) {
        return false;
    }
    s_bh.online = true;
    s_bh.fails  = 0U;
    s_bh_skip   = 0U;
    return true;
}

/* ---- bh_cycle ----
 * Paso del BH1750 en cada ciclo. Este sensor mide solo en modo continuo, por lo que no usa dos fases:
 * lee directamente. Antes pregunta al driver si la medicion esta lista; si no lo esta, espera hasta
 * ACQ_BH_MAX_SKIP ciclos y despues lee igual. Con un dato en rango lo publica y le pide al driver que
 * ajuste la sensibilidad segun los lux (AutoAdjust); los lux fuera de rango se reportan como
 * E_SENS_RANGE. */
static void bh_cycle(SharedData_t *d)
{
    if (!s_bh.online) {
        if (retry_due(&s_bh) && bh_init()) printf("[ACQ] BH1750 recuperado\r\n");
        return;
    }

    /* Tras un cambio de MTreg la medicion tarda mas: se espera, pero no indefinidamente */
    if (!BH1750_IsMeasurementReady(&s_bh_dev, true)) {
        if (++s_bh_skip < ACQ_BH_MAX_SKIP) return;
    }
    s_bh_skip = 0U;

    float lux = 0.0f;
    bool ok = false;

    if (BH1750_ReadLightLevel(&s_bh_dev, &lux) == BH1750_OK) {
        if (in_range(lux, BH_LUX_MIN, BH_LUX_MAX)) {
            d->lux = lux;
            ok = true;
            (void)BH1750_AutoAdjust(&s_bh_dev, lux);
        } else {
            Error_Report(E_SENS_RANGE, SEV_NONCRITICAL, SENS_BH1750);
        }
    } else {
        s_i2c_err_cycle++;
        Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_BH1750);
    }

    sens_result(d, &s_bh, SENS_BH1750, ok);
}

/* ------------------------------------------------------------------------- */
/* DS18B20 (1-Wire, dos fases)                                               */
/* ------------------------------------------------------------------------- */
/* Todo lo del DS18B20 solo se compila si ACQ_USE_DS18B20 = 1 (task_acq.h) */
#if ACQ_USE_DS18B20
/* Un scratchpad en ceros (DQ clavada en bajo o sin pull-up) tiene CRC valido y se lee como 0,0 C.
 * En esta aplicacion 0,0 exacto no es una lectura real: se rechaza. */
#ifndef ACQ_DS_REJECT_ZERO
#define ACQ_DS_REJECT_ZERO 1
#endif

static DS18B20_Status_t s_ds_init_st = DS18B20_OK;

/* ---- ds_status_name ----
 * Traduce un codigo de estado del driver DS18B20 a un texto que orienta sobre la causa probable
 * (cableado, pull-up, timer). Se usa solo para mensajes por consola. */
static const char *ds_status_name(DS18B20_Status_t st)
{
    switch (st) {
    case DS18B20_OK:            return "OK";
    case DS18B20_ERR_NO_DEVICE: return "sin presencia: revisar cableado, pull-up de 4,7k y alimentacion";
    case DS18B20_ERR_CRC:       return "CRC invalido";
    case DS18B20_ERR_TIMEOUT:   return "timeout";
    case DS18B20_ERR_TIMER:     return "timer mal configurado: tick de 1 us y ARR 65535";
    default:                    return "parametros invalidos";
    }
}

/* ---- ds_reject ----
 * Una lectura con CRC valido pero imposible (85,0 de reset, 0,0 o fuera de rango) se rechaza: se
 * reporta E_SENS_RANGE y el motivo se imprime solo las 3 primeras veces para no llenar la consola. */
/* Registra un rechazo y avisa el motivo (solo las primeras veces, para no inundar la consola) */
static void ds_reject(const char *why)
{
    static uint8_t shown = 0U;
    if (shown < 3U) {
        shown++;
        printf("[ACQ] DS18B20 lectura rechazada: %s\r\n", why);
    }
    Error_Report(E_SENS_RANGE, SEV_NONCRITICAL, SENS_DS18B20);
}

/* true cuando DS18B20_Init ya tuvo exito una vez; los reintentos posteriores ya no repiten esa parte */
static bool s_ds_inited;               /* DS18B20_Init ya se ejecuto con exito una vez */

/* ---- ds_driver_init ----
 * Inicializa el driver del DS18B20 hasta ACQ_DS_INIT_TRIES veces. Solo se repite cuando el error
 * es de timer (ERR_TIMER, por ejemplo una interrupcion que cae durante la medicion del tiempo);
 * cualquier otro error corta de inmediato porque reintentar no lo arregla. Entre intentos espera
 * 3 ms con HAL_Delay (bloqueante); solo ocurre en el arranque o en un reintento. */
/* DS18B20_Init verifica el timer midiendo 2 ms contra el SysTick (+-5 %). Si una interrupcion cae en esa
 * medicion devuelve ERR_TIMER aunque el timer este bien: se repite unas veces. Antes de cada intento se
 * limpia la estructura y se detiene el timer, porque Init no acepta una segunda llamada sobre un estado
 * ya usado (devolvia "parametros invalidos"). */
#define ACQ_DS_INIT_TRIES 3U

static bool ds_driver_init(void)
{
    for (uint8_t i = 0U; i < ACQ_DS_INIT_TRIES; i++) {
        memset(&s_ow, 0, sizeof s_ow);
        if (s_ow_tim != NULL) (void)HAL_TIM_Base_Stop(s_ow_tim);

        s_ds_init_st = DS18B20_Init(&s_ow, s_ow_port, s_ow_pin, s_ow_tim);
        if (s_ds_init_st == DS18B20_OK) return true;

        printf("[ACQ] DS18B20 init fallo (intento %u/%u): %s (cod %d)\r\n", (unsigned)(i + 1U),
               (unsigned)ACQ_DS_INIT_TRIES, ds_status_name(s_ds_init_st), (int)s_ds_init_st);
        if (s_ds_init_st != DS18B20_ERR_TIMER) break;      /* sin presencia u otro error: reintentar no sirve */
        HAL_Delay(3U);
    }
    return false;
}

/* ---- ds_init ----
 * Deja el DS18B20 listo: la primera vez inicializa el driver y despues, en cada reintento, solo
 * verifica que el sensor siga presente disparando una conversion. Si la conversion arranca, el
 * sensor queda online y con una medicion en curso (armed). */
/* Tras el primer init exitoso, los reintentos solo comprueban presencia disparando una conversion. */
static bool ds_init(void)
{
    s_ds.last_try = HAL_GetTick();

    if (!s_ds_inited) {
        if (!ds_driver_init()) return false;
        s_ds_inited = true;
    }

    DS18B20_Status_t st = DS18B20_StartAllConversion(&s_ow);
    if (st != DS18B20_OK) {
        s_ds_init_st = st;
        printf("[ACQ] DS18B20 reintento fallo: %s (cod %d)\r\n", ds_status_name(st), (int)st);
        return false;
    }

    s_ds.online = true;
    s_ds.fails  = 0U;
    s_ds.armed  = true;
    return true;
}

/* ---- Estadistica del 1-Wire ----
 * Cuenta lecturas buenas, con CRC malo, con timeout y rechazadas, y cada ACQ_DS_STATS_S segundos
 * imprime el porcentaje de error. Sirve para medir que tan confiable es el cableado del 1-Wire. */
/* Estadistica de lecturas: sirve para medir la tasa de errores del 1-Wire (ver ACQ_DS_STATS_S) */
#ifndef ACQ_DS_STATS_S
#define ACQ_DS_STATS_S 60U            /* periodo del informe en segundos; 0 = sin informe */
#endif
static uint32_t s_ds_n_ok, s_ds_n_crc, s_ds_n_to, s_ds_n_rej;
static uint32_t s_ds_stats_t0;

static void ds_stats_report(void)
{
#if ACQ_DS_STATS_S > 0U
    if (!Tick_Elapsed(s_ds_stats_t0, ACQ_DS_STATS_S * 1000U)) return;
    s_ds_stats_t0 = HAL_GetTick();
    uint32_t tot = s_ds_n_ok + s_ds_n_crc + s_ds_n_to + s_ds_n_rej;
    if (tot == 0U) return;
    uint32_t bad = tot - s_ds_n_ok;
    uint32_t pm  = (bad * 1000U) / tot;                 /* por mil, sin usar float en printf */
    printf("[DS18B20] lecturas=%lu ok=%lu crc=%lu timeout=%lu rechazadas=%lu  error=%lu.%lu %%\r\n",
           (unsigned long)tot, (unsigned long)s_ds_n_ok, (unsigned long)s_ds_n_crc,
           (unsigned long)s_ds_n_to, (unsigned long)s_ds_n_rej,
           (unsigned long)(pm / 10U), (unsigned long)(pm % 10U));
#endif
}

/* ---- ds_cycle ----
 * Paso del DS18B20 en cada ciclo, en dos fases como el HTU21. La lectura se descarta si vale 85,0
 * (valor al encender: la conversion no se hizo), 0,0 exacto (linea clavada en bajo o sin pull-up,
 * se puede deshabilitar con ACQ_DS_REJECT_ZERO) o esta fuera de rango. Un error de CRC y un
 * timeout se reportan por separado. El 1-Wire no cuenta como falla de bus I2C. */
static void ds_cycle(SharedData_t *d)
{
    if (!s_ds.online) {
        if (retry_due(&s_ds) && ds_init()) printf("[ACQ] DS18B20 recuperado\r\n");
        return;
    }

    bool evaluated = false;
    bool ok = false;

    /* Fase 1: leer el resultado de la conversion disparada en el ciclo anterior */
    if (s_ds.armed) {
        float t = 0.0f;
        DS18B20_Status_t st = DS18B20_ReadTempByROM(&s_ow, NULL, &t);   /* un solo sensor: SKIP ROM */
        evaluated = true;

        if (st == DS18B20_OK) {
            if (fabsf(t - 85.0f) < 0.01f) {                /* valor de reset: la conversion no se hizo */
                s_ds_n_rej++;
                ds_reject("85,0 (valor de reset: sin VDD o conversion no ejecutada)");
            } else if (ACQ_DS_REJECT_ZERO && (fabsf(t) < 0.001f)) {   /* lectura en ceros */
                s_ds_n_rej++;
                ds_reject("0,0 (DQ clavada en bajo o sin pull-up)");
            } else if (in_range(t, DS_T_MIN, DS_T_MAX)) {
                d->temp_ds18b20 = t;
                ok = true;
                s_ds_n_ok++;
            } else {
                s_ds_n_rej++;
                ds_reject("fuera de rango");
            }
        } else if (st == DS18B20_ERR_CRC) {
            s_ds_n_crc++;
            Error_Report(E_SENS_CRC, SEV_NONCRITICAL, SENS_DS18B20);
        } else {
            s_ds_n_to++;
            Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_DS18B20);
        }
    }

    /* Fase 2: disparar la conversion siguiente */
    s_ds.armed = (DS18B20_StartAllConversion(&s_ow) == DS18B20_OK);
    if (!s_ds.armed && !evaluated) {
        evaluated = true;
        Error_Report(E_SENS_TIMEOUT, SEV_NONCRITICAL, SENS_DS18B20);
    }

    if (evaluated) sens_result(d, &s_ds, SENS_DS18B20, ok);
    ds_stats_report();
}
#endif /* ACQ_USE_DS18B20 */

/* ------------------------------------------------------------------------- */
/* API                                                                       */
/* ------------------------------------------------------------------------- */
/* ---- Acq_Init ----
 * Inicializa todos los dispositivos de la adquisicion, de a uno, y los deja online u offline. Antes
 * mira el estado del bus: en reposo SCL y SDA tienen que estar en alto; si alguna esta en bajo
 * intenta recuperar el bus. Un dispositivo que no responde se reporta (E_INIT_PERIPH, o
 * E_RTC_INVALID para el RTC) y queda offline para que Task_Acquire lo reintente despues. */
void Acq_Init(const AcqConfig_t *cfg)
{
    s_hi2c = cfg->hi2c;
#if ACQ_USE_DS18B20
    s_ow_tim  = cfg->htim_1wire;
    s_ow_port = cfg->ow_port;
    s_ow_pin  = cfg->ow_pin;
#endif

    printf("[ACQ] inicializando dispositivos\r\n");

    /* Diagnostico del bus: en reposo SCL y SDA deben estar en alto */
    bool scl = true, sda = true;
    I2C_ReadLines(&scl, &sda);
    printf("[I2C] reposo: SCL=%u SDA=%u\r\n", (unsigned)scl, (unsigned)sda);
    if (!scl || !sda) {
        bool freed = I2C_BusRecover(s_hi2c);
        I2C_ReadLines(&scl, &sda);
        printf("[I2C] linea en bajo, bus %s: SCL=%u SDA=%u\r\n",
               freed ? "recuperado" : "sigue colgado", (unsigned)scl, (unsigned)sda);
    }

    /* Un dispositivo por vez; ninguno detiene el arranque de los demas */
    if (rtc_init()) {
        printf("[ACQ] DS3231 OK%s\r\n", s_rtc_trusted ? "" : " (OSF activo: hora no confiable)");
    } else {
        printf("[ACQ] DS3231 no responde\r\n");
        Error_Report(E_RTC_INVALID, SEV_NONCRITICAL, SENS_RTC);
    }

    if (htu_init()) {
        printf("[ACQ] HTU21 OK\r\n");
    } else {
        printf("[ACQ] HTU21 no responde\r\n");
        Error_Report(E_INIT_PERIPH, SEV_RETRY, SENS_HTU21);
    }

    if (bmp_init()) {
        printf("[ACQ] BMP180 OK\r\n");
    } else {
        printf("[ACQ] BMP180 no responde\r\n");
        Error_Report(E_INIT_PERIPH, SEV_RETRY, SENS_BMP180);
    }

    if (bh_init()) {
        printf("[ACQ] BH1750 OK\r\n");
    } else {
        printf("[ACQ] BH1750 no responde\r\n");
        Error_Report(E_INIT_PERIPH, SEV_RETRY, SENS_BH1750);
    }

#if ACQ_USE_DS18B20
    if (ds_init()) {
        printf("[ACQ] DS18B20 OK\r\n");
    } else {
        printf("[ACQ] DS18B20 no responde (%s)\r\n", ds_status_name(s_ds_init_st));
        Error_Report(E_INIT_PERIPH, SEV_RETRY, SENS_DS18B20);
    }
    /* Nivel de la linea de datos con el bus liberado: tiene que estar en alto por la pull-up */
    printf("[ACQ] DS18B20 DQ en reposo: %s\r\n",
           (HAL_GPIO_ReadPin(s_ow_port, s_ow_pin) == GPIO_PIN_SET)
               ? "alta (correcto)" : "BAJA: cortocircuito, pull-up ausente o mal conectada");
#endif
}

/* ---- Acq_Poll ----
 * Se llama en cada vuelta del lazo principal. Hace avanzar la maquina de estado del driver del HTU21
 * y del BMP180 (solo si estan online) y levanta las banderas que despues consume Task_Acquire. No
 * bloquea ni valida nada. */
void Acq_Poll(void)
{
    if (s_htu.online) {
        HTU2X_Status_t st = HTU2X_Process();
        if (st == HTU2X_DATA_READY)     s_htu_new = true;
        else if (st == HTU2X_ERROR_CRC) s_htu_crc = true;
    }

    if (s_bmp.online) {
        if (BMP180_Process(&s_bmp_dev) == BMP180_DATA_READY) s_bmp_new = true;
    }
}

/* ---- Task_Acquire ----
 * Un ciclo completo de adquisicion, una vez por segundo. Pone a cero los contadores del ciclo, corre
 * el paso de cada dispositivo y, al final, decide si hay que sospechar del bus I2C: con dos o mas
 * dispositivos de comunicacion fallando en el mismo ciclo se reporta E_I2C_BUS, se recupera el bus
 * y se fuerza el reinicio del HTU21 y del BMP180. */
void Task_Acquire(void)
{
    SharedData_t *d = Data_Edit();
    s_i2c_err_cycle = 0U;
    s_retry_used    = false;

    rtc_cycle(d);
    htu_cycle(d);
    bmp_cycle(d);
    bh_cycle(d);
#if ACQ_USE_DS18B20
    ds_cycle(d);
#endif

    /* Varios dispositivos fallando a la vez en el mismo bus: se sospecha del bus, no de los sensores */
    if (s_i2c_err_cycle >= 2U) {
        Error_Report(E_I2C_BUS, SEV_RETRY, 0U);
        bool freed = I2C_BusRecover(s_hi2c);
        printf("[I2C] %u fallas en el ciclo: bus %s\r\n",
               (unsigned)s_i2c_err_cycle, freed ? "recuperado" : "SDA sigue en bajo");
        force_retry(&s_htu);      /* sus maquinas de estado pudieron quedar a medias */
        force_retry(&s_bmp);
    }
}
