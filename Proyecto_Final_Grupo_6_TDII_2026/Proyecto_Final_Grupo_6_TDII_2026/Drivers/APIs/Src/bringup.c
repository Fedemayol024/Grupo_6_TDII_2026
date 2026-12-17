/**
 * @file bringup.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Capa de integración del datalogger: hardware, servicios por vuelta, etapas por segundo y SD.
 * @details Enlaza la máquina de estados (task_mef.c) con los módulos del sistema: inicializa los
 *          periféricos, atiende en cada vuelta la consola, los sensores, la pantalla, el micrófono y el
 *          Bluetooth, ejecuta las cuatro etapas del ciclo de 1 s y maneja el registro en la tarjeta SD.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Que es este archivo
 *  -------------------
 *  Es el "pegamento" entre la maquina de estados (task_mef.c) y todo lo demas.
 *  La MEF decide CUANDO hacer cada cosa; este archivo sabe COMO hacerla:
 *
 *    - Bringup_HwInit()    inicializa todos los perifericos y modulos (estado INIT).
 *    - Bringup_Service()   se llama en CADA vuelta del while(1): atiende consola,
 *                          sensores, pantalla, microfono, Bluetooth y teclas.
 *    - Bringup_StepAcq()   etapa ADQUISICION   (1 vez por segundo).
 *    - Bringup_StepControl() etapa CONTROL     (1 vez por segundo).
 *    - Bringup_StepLog()   etapa REGISTRO      (1 vez por segundo): escribe en la SD.
 *    - Bringup_StepComm()  etapa COMUNICACION  (1 vez por segundo): consola y Bluetooth.
 *    - Bringup_Sd*()       funciones que usa el menu de la pantalla para la SD.
 *
 *  Orden del archivo
 *  -----------------
 *    1. Includes y opciones de compilacion
 *    2. Variables internas (estado de la SD, del ventilador, etc.)
 *    3. Causa del reset
 *    4. Ajuste opcional del RTC con la hora de compilacion
 *    5. Manejo de la tarjeta SD (montaje, reintentos, escritura)
 *    6. Armado de la linea CSV
 *    7. Inicializacion del hardware
 *    8. Servicio por vuelta (consola, teclas, sensores)
 *    9. Etapas por segundo que llama la MEF
 *   10. Funciones de apoyo para el menu y la MEF
 *
 *  Nota sobre los nombres
 *  ----------------------
 *  Se llama "bringup" porque nacio como codigo de puesta en marcha (pruebas de a
 *  una fase por vez). Con el tiempo paso a ser la capa de integracion definitiva.
 * ============================================================================
 */

#include "bringup.h"
#include "main.h"
#include "fatfs.h"
#include "time_service.h"
#include "shared_data.h"
#include "error_mgr.h"
#include "task_acq.h"
#include "rtc_ds3231_STM32.h"
#include <uart_STM32.h>
#include "cooler_mosfet_STM32.h"
#include "task_ctrl.h"
#include "task_hmi.h"
#include "task_mef.h"
#include "watchdog.h"
#include "task_mic.h"
#include "task_bt.h"
#include "fmt_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== */
/*  1. OPCIONES DE COMPILACION Y CONSTANTES                                   */
/* ========================================================================== */

/*
 * BRINGUP_SET_RTC: ajuste unico del reloj.
 *   0 = no toca el DS3231 (valor normal).
 *   1 = al arrancar, carga en el DS3231 la fecha y hora en que se compilo el
 *       programa. Se usa UNA sola vez y se vuelve a 0, porque si no cada reset
 *       pisaria la hora con la de compilacion.
 */
/* 1 = ajusta el DS3231 con la hora de compilacion (usar una sola vez y volver a 0) */
#ifndef BRINGUP_SET_RTC
#define BRINGUP_SET_RTC 0
#endif

/* Nombre del archivo donde se guardan los registros en la tarjeta SD */
#define LOG_FILE        "DATOS.CSV"

/*
 * Formato del registro: una fila por segundo, 16 campos separados por comas.
 * Los campos sin dato (sensor invalido) quedan vacios, no en cero.
 *
 *   idx          numero de registro desde el arranque (no se reinicia al remontar)
 *   fecha_hora   timestamp del RTC (o tiempo en ticks si el RTC no es valido)
 *   hora_valida  1 si la hora viene del RTC, 0 si es solo un contador
 *   ticks_ms     milisegundos desde el arranque (HAL_GetTick)
 *   t_ds18b20, t_htu21, t_bmp180   las tres temperaturas
 *   humedad, presion_hpa, lux      resto de las magnitudes
 *   ruido_db     nivel de ruido del microfono
 *   valid_mask   mascara de bits de que sensores estan validos (en hexadecimal)
 *   t_control    temperatura que uso el control del ventilador
 *   fuente       de que sensor salio t_control
 *   consigna     setpoint en grados
 *   duty_fan     porcentaje de ventilador encendido
 *
 * Este encabezado tambien se manda por Bluetooth al conectarse una app.
 */
/* Formato del registro (una fila por segundo). Los campos sin dato quedan vacios.
 * ruido_db viene del microfono (vacio si no es valido); fuente es DS18B20, HTU21 o BMP180. */
#define LOG_HEADER      "idx,fecha_hora,hora_valida,ticks_ms,t_ds18b20,t_htu21,t_bmp180,humedad,presion_hpa,lux,ruido_db,valid_mask,t_control,fuente,consigna,duty_fan\r\n"

/*
 * Politica de la SD:
 *  - f_sync fuerza a que lo escrito se grabe fisicamente en la tarjeta. Hacerlo
 *    en cada registro es lo mas seguro pero lo mas lento, por eso se hace cada
 *    SD_SYNC_EVERY registros: si se corta la energia se pierden como maximo los
 *    ultimos 4 segundos de datos.
 *  - Si el montaje falla, se reintenta rapido (cada SD_RETRY_FAST_MS) las
 *    primeras SD_RETRY_FAST_N veces y despues cada SD_RETRY_MS.
 */
#define SD_SYNC_EVERY   5U
#define SD_RETRY_MS     10000U   /* reintento lento, una vez agotados los rapidos */
#define SD_RETRY_FAST_MS 5000U   /* primeros reintentos, justo despues de un reset */
#define SD_RETRY_FAST_N  3U

/* Manejadores de perifericos que genera CubeMX en main.c y que usamos aca */
extern SPI_HandleTypeDef hspi3;     /* SPI de la MicroSD (CubeMX) */
extern I2C_HandleTypeDef  hi2c1;    /* bus I2C compartido por los sensores */
extern UART_HandleTypeDef huart3;   /* consola por el USB del ST-LINK */
#if ACQ_USE_DS18B20
extern TIM_HandleTypeDef  htim3;    /* base de tiempo de 1 us para el 1-Wire del DS18B20 */
#endif

/*
 * BRINGUP_FAN: habilita todo lo relacionado con el ventilador.
 *   1 = el driver del ventilador, el control automatico, las teclas de consola
 *       y el autochequeo del PWM quedan compilados.
 *   0 = esa parte no se compila.
 *
 * IMPORTANTE: este archivo SOLO compila con BRINGUP_FAN = 1. Con 0 faltan
 * s_fan_auto (la usan Bringup_FanIsAuto y Bringup_FanAuto) y las declaraciones
 * extern de hadc1, htim2 y huart6 (las usan Bringup_HwInit con el microfono y el
 * Bluetooth), porque todas viven dentro del bloque #if BRINGUP_FAN. Por eso el
 * valor por defecto de abajo es 1. Si se define BRINGUP_FAN como simbolo del
 * proyecto, ese valor tiene prioridad (por el #ifndef).
 *
 * ATENCION: las teclas de consola del microfono (m, k) y del Bluetooth (b) estan
 * dentro de este mismo bloque, asi que tambien dependen de BRINGUP_FAN.
 */
/* 1 = prueba del ventilador por consola: teclas 0 a 9 (0 a 90 %), a (100 %), s (estado seguro) */
#ifndef BRINGUP_FAN
#define BRINGUP_FAN 1
#endif
#if BRINGUP_FAN
/* Timer y canal que generan el PWM del ventilador (TIM4 canal 1, pin PD12) */
#ifndef BRINGUP_FAN_TIM
#define BRINGUP_FAN_TIM  htim4
#endif
#ifndef BRINGUP_FAN_CH
#define BRINGUP_FAN_CH   TIM_CHANNEL_1
#endif
#ifndef BRINGUP_CTRL
#define BRINGUP_CTRL     1         /* 1 = el ventilador arranca en modo automatico (control por temperatura) */
#endif
#ifndef BRINGUP_FAN_HZ
#define BRINGUP_FAN_HZ   50U       /* frecuencia PWM al arrancar (0 = la que dejo CubeMX) */
#endif
extern TIM_HandleTypeDef BRINGUP_FAN_TIM;
static Cooler_t         s_fan;        /* instancia del driver del ventilador */
static Cooler_Status_t  s_fan_st;     /* resultado de la inicializacion del ventilador */
/* Frecuencias que recorre la tecla f (la primera es la que deja CubeMX) */
static const uint32_t   k_fan_freq[] = { 25000U, 10000U, 5000U, 1000U, 500U, 200U, 100U, 50U, 20U, 10U };
static uint8_t          s_fan_fi;          /* indice actual dentro de k_fan_freq */
static bool             s_fan_fentry;      /* capturando una frecuencia: f, digitos y Enter */
static uint32_t         s_fan_fval;        /* valor numerico que se va tipeando */
static uint8_t          s_fan_fdigits;     /* cantidad de digitos tipeados hasta ahora */
static uint32_t         s_fan_ftick;       /* instante del ultimo digito (o de la tecla h) */
#if MIC_ENABLE
extern ADC_HandleTypeDef hadc1;            /* ADC del microfono */
extern TIM_HandleTypeDef htim2;            /* timer que dispara el ADC a 10 kHz */
/* Captura por consola del valor de referencia para calibrar el microfono (tecla k) */
static bool             s_mic_entry;       /* captura de dB de referencia (tecla k) */
static uint32_t         s_mic_val;
static uint8_t          s_mic_dig;
static uint32_t         s_mic_tick;
#endif
#if BT_ENABLE
extern UART_HandleTypeDef huart6;          /* UART del modulo Bluetooth HC-05 */
#endif
static bool             s_fan_auto;        /* true: Task_Control manda; false: teclas */
#endif

/* ========================================================================== */
/*  2. ESTADO INTERNO                                                         */
/* ========================================================================== */

/* Estado de la tarjeta SD y del archivo de registro */
static bool     s_sd_ok;         /* true = tarjeta montada y archivo abierto */
static bool     s_boot_logged;   /* ya se escribio la linea "# BOOT reset=..." en este arranque */
static FIL      s_file;          /* archivo DATOS.CSV abierto (estructura de FatFs) */
static uint32_t s_rec;           /* registros escritos desde el arranque (no se reinicia al remontar) */
static uint32_t s_sd_last_try;   /* instante (ms) del ultimo intento de montaje */
static uint8_t  s_sd_fails;      /* intentos de montaje fallidos seguidos */
static bool     s_sd_hold;       /* expulsada por el usuario: no se reintenta el montaje */
static bool     s_log_on = true; /* false = tarjeta montada pero sin escribir registros */
static uint32_t s_acq_max_us;    /* peor tiempo de ADQUISICION visto (para diagnostico) */
static char     s_reset_cause[16] = "desconocida";   /* texto de la causa del ultimo reset */

/* ========================================================================== */
/*  3. CAUSA DEL RESET                                                        */
/* ========================================================================== */

/*
 * Lee el registro RCC->CSR, que el micro actualiza solo al reiniciarse, y deja
 * en s_reset_cause un texto con la causa (IWDG, power-on, pin, etc.).
 * Despues borra las banderas: si no se borraran, quedarian pegadas y el proximo
 * reset mostraria una causa vieja.
 * El orden del if/else importa: si hay varias banderas, gana la primera.
 */
/* ------------------------------------------------------------------------- */
static void read_reset_cause(void)
{
    uint32_t csr = RCC->CSR;
    const char *c = "desconocida";

    if      (csr & RCC_CSR_IWDGRSTF)  c = "IWDG";        /* el watchdog reinicio el sistema */
    else if (csr & RCC_CSR_WWDGRSTF)  c = "WWDG";
    else if (csr & RCC_CSR_SFTRSTF)   c = "software";    /* NVIC_SystemReset() */
    else if (csr & RCC_CSR_LPWRRSTF)  c = "low-power";
    else if (csr & RCC_CSR_PORRSTF)   c = "power-on";    /* encendido */
    else if (csr & RCC_CSR_BORRSTF)   c = "brown-out";   /* caida de tension */
    else if (csr & RCC_CSR_PINRSTF)   c = "pin";         /* boton de reset */

    strncpy(s_reset_cause, c, sizeof(s_reset_cause) - 1);
    __HAL_RCC_CLEAR_RESET_FLAGS();
}

/* ========================================================================== */
/*  4. AJUSTE DEL RTC CON LA HORA DE COMPILACION (opcional)                   */
/* ========================================================================== */

/*
 * Solo se compila si BRINGUP_SET_RTC = 1. Toma las macros __DATE__ y __TIME__
 * del compilador ("Nov 18 2026", "02:16:07") y las convierte a los campos que
 * espera el DS3231. Sirve para poner el reloj en hora la primera vez sin
 * necesitar la app de PC. La hora queda atrasada lo que tardo la compilacion y
 * la carga, asi que es un ajuste aproximado.
 */
/* ------------------------------------------------------------------------- */
#if BRINGUP_SET_RTC
/* Dia de la semana por el metodo de Sakamoto: devuelve 1 = domingo ... 7 = sabado */
static uint8_t day_of_week(uint16_t y, uint8_t m, uint8_t d)   /* 1 = domingo */
{
    static const uint8_t t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return (uint8_t)((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7) + 1;
}

/* Convierte __DATE__ y __TIME__ al formato del DS3231. Devuelve false si el mes no se reconoce. */
static bool build_time(DS3231_Time *t)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *d  = __DATE__;      /* "Nov 18 2026" */
    const char *tm = __TIME__;      /* "02:16:07"    */
    char m[4] = { d[0], d[1], d[2], 0 };
    const char *p = strstr(months, m);          /* posicion del mes en la lista: cada mes ocupa 3 letras */
    if (p == NULL) return false;

    t->month        = (uint8_t)((p - months) / 3 + 1);
    t->day_of_month = (uint8_t)atoi(d + 4);
    t->year         = (uint8_t)(atoi(d + 7) - 2000);    /* el DS3231 guarda solo dos digitos del anio */
    t->hours        = (uint8_t)atoi(tm);
    t->minutes      = (uint8_t)atoi(tm + 3);
    t->seconds      = (uint8_t)atoi(tm + 6);
    t->day_of_week  = day_of_week((uint16_t)(2000 + t->year), t->month, t->day_of_month);
    return true;
}
#endif

/* ------------------------------------------------------------------------- */
/* fv() es el formateo sin %f compartido con la HMI */
/* (Fmt_Fixed imprime un float con 0, 1 o 2 decimales sin usar printf de float,
 *  que en newlib-nano no viene activado; si el dato no es valido escribe un texto fijo) */
#define fv Fmt_Fixed

/* ========================================================================== */
/*  5. MANEJO DE LA TARJETA SD                                                */
/* ========================================================================== */

/*
 * Flujo general de la SD:
 *
 *   sd_open()  --->  sd_open_once()  ---> monta FatFs, abre DATOS.CSV, escribe
 *                                          encabezado y marca de arranque
 *        |
 *        +-- si falla, s_sd_fails sube y el reintento lo hace Bringup_StepLog()
 *            cuando se cumple sd_retry_ms()
 *
 *   Durante el registro, si una escritura falla: sd_close(), s_sd_fails = 1 y
 *   vuelven los reintentos rapidos.
 */

/* Escribe un texto en el archivo abierto. Devuelve true solo si se escribieron todos los bytes. */
/* ------------------------------------------------------------------------- */
static bool sd_write(const char *s)
{
    UINT bw = 0;                  /* bytes realmente escritos */
    size_t n = strlen(s);
    FRESULT r = f_write(&s_file, s, (UINT)n, &bw);
    return (r == FR_OK) && (bw == n);
}

/* Cierra el archivo, desmonta el volumen y apaga LD2 (indicador de SD montada) */
static void sd_close(void)
{
    f_close(&s_file);
    f_mount(NULL, USERPath, 0);        /* NULL = desmontar */
    s_sd_ok = false;
    HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_RESET);
}

/* La capa generica de FatFS (ff_gen_drv.c) llama a USER_initialize() solo si el disco figura como
 * "no inicializado" y, tras un init exitoso, ya no vuelve a llamarla. Para forzar una inicializacion
 * nueva de la tarjeta (por ejemplo al sacarla y volver a ponerla) hay que desvincular y volver a
 * vincular el driver. */
static void sd_relink_driver(void)
{
    (void)FATFS_UnLinkDriver(USERPath);
    (void)FATFS_LinkDriver(&USER_Driver, USERPath);
}

/* Si una transferencia se corto a mitad (tarjeta sacada en plena escritura), el SPI puede quedar con
 * banderas de error o en estado BUSY y devolver basura para siempre. Se reinicializa el periferico. */
#ifndef SD_RESET_SPI
#define SD_RESET_SPI 0   /* 0 = desactivado: con el reinicio del SPI la tarjeta dejo de montar (probado en placa) */
#endif
static void sd_reset_spi(void)
{
#if SD_RESET_SPI
    HAL_GPIO_WritePin(SD_CS_GPIO_Port, SD_CS_Pin, GPIO_PIN_SET);    /* tarjeta deseleccionada */
    (void)HAL_SPI_DeInit(&hspi3);
    (void)HAL_SPI_Init(&hspi3);
#endif
}

/*
 * Un intento completo de dejar la SD lista para registrar. Pasos:
 *   1. Desmonta cualquier montaje anterior y fuerza una inicializacion nueva.
 *   2. Monta el sistema de archivos (f_mount con opcion 1 = monta ya, no despues).
 *   3. Abre DATOS.CSV (lo crea si no existe) y se posiciona al final para agregar.
 *   4. Si el archivo esta vacio, escribe el encabezado de columnas.
 *   5. La primera vez en este arranque, escribe una linea "# BOOT reset=<causa>".
 *   6. Sincroniza, y si todo salio bien enciende LD2.
 * Devuelve true si la tarjeta quedo lista. Cualquier falla deja todo desmontado.
 */
static bool sd_open_once(void)
{
    FRESULT r;
    s_sd_last_try = HAL_GetTick();      /* se anota el instante para espaciar los reintentos */

    (void)f_mount(NULL, USERPath, 0);   /* descarta cualquier montaje anterior */
    sd_reset_spi();                     /* SPI limpio: descarta estados de error de una transferencia cortada */
    sd_relink_driver();                 /* fuerza una inicializacion nueva de la tarjeta */

    r = f_mount(&USERFatFS, USERPath, 1);
    if (r != FR_OK) {
        /* codigo 3 = FR_NOT_READY: la tarjeta no respondio por SPI */
        printf("[SD] f_mount fallo (%d) spi_estado=%d spi_err=0x%lX\r\n", (int)r,
               (int)HAL_SPI_GetState(&hspi3), (unsigned long)HAL_SPI_GetError(&hspi3));
        return false;
    }

    r = f_open(&s_file, LOG_FILE, FA_OPEN_ALWAYS | FA_WRITE);
    if (r != FR_OK) {
        printf("[SD] f_open fallo (%d)\r\n", (int)r);
        f_mount(NULL, USERPath, 0);
        return false;
    }

    /* Se posiciona al final del archivo para agregar sin borrar lo anterior */
    bool ok = (f_lseek(&s_file, f_size(&s_file)) == FR_OK);

    if (ok && f_size(&s_file) == 0) {
        ok = sd_write(LOG_HEADER);          /* archivo nuevo: primero el encabezado de columnas */
    }
    if (ok && !s_boot_logged) {
        /* Marca de arranque: las lineas que empiezan con # son comentarios, no datos */
        char line[48];
        snprintf(line, sizeof line, "# BOOT reset=%s\r\n", s_reset_cause);
        ok = sd_write(line);
        if (ok) s_boot_logged = true;       /* se escribe una sola vez por arranque, no en cada remontaje */
    }
    if (ok) ok = (f_sync(&s_file) == FR_OK);

    if (!ok) {
        printf("[SD] error preparando el archivo\r\n");
        f_close(&s_file);
        f_mount(NULL, USERPath, 0);
        return false;
    }

    HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_SET);    /* LD2 encendido = SD montada */
    printf("[SD] montada, registrando en %s\r\n", LOG_FILE);
    return true;
}

/* Tras un reset la tarjeta puede seguir ocupada con una operacion interna interrumpida:
 * se reintenta rapido unas veces (diseno: 3 fallos) y despues cada SD_RETRY_MS. */
/* Envuelve sd_open_once() y lleva la cuenta de fallos seguidos (s_sd_fails), que decide
 * si el proximo reintento es rapido o lento. Un exito pone la cuenta en cero. */
static bool sd_open(void)
{
    bool ok = sd_open_once();
    if (ok) {
        s_sd_fails = 0U;
    } else if (s_sd_fails < 255U) {     /* tope para que el contador no de la vuelta */
        s_sd_fails++;
    }
    return ok;
}

/* Cuantos milisegundos esperar antes del proximo reintento de montaje */
static uint32_t sd_retry_ms(void)
{
    /* s_sd_fails cuenta tambien el intento que fallo primero: N reintentos rapidos = fallos 1..N */
    return (s_sd_fails <= SD_RETRY_FAST_N) ? SD_RETRY_FAST_MS : SD_RETRY_MS;
}

/* ========================================================================== */
/*  6. ARMADO DE LA LINEA CSV                                                 */
/* ========================================================================== */

/*
 * Arma en "out" una linea con el formato de LOG_HEADER a partir de los datos
 * compartidos. El mismo texto se usa para la SD y para el Bluetooth, asi que
 * ambos siempre muestran exactamente lo mismo.
 * Cada valor se pasa por fv(): si el sensor no esta valido (bit apagado en
 * valid_mask) el campo queda vacio en vez de mostrar un numero enganoso.
 */
/* ------------------------------------------------------------------------- */
static void build_record(char *out, size_t len, const char *ts, const SharedData_t *d)
{
    char a[12], b[12], c[12], h[12], p[12], l[12], tc[12], sp[12], du[12], nz[12];
    bool ctrl_ok = (d->control_source != CTRL_SRC_NONE);    /* hay temperatura de control valida */

    /* Temperaturas, 1 decimal. Humedad y temperatura del HTU21 comparten validez, igual que presion y BMP180 */
    fv(a,  sizeof a,  d->temp_ds18b20, (d->valid_mask & SENS_DS18B20) != 0U, 1, "");
    fv(b,  sizeof b,  d->temp_htu21,   (d->valid_mask & SENS_HTU21)   != 0U, 1, "");
    fv(c,  sizeof c,  d->temp_bmp180,  (d->valid_mask & SENS_BMP180)  != 0U, 1, "");
    fv(h,  sizeof h,  d->humidity,     (d->valid_mask & SENS_HTU21)   != 0U, 1, "");
    fv(p,  sizeof p,  d->pressure,     (d->valid_mask & SENS_BMP180)  != 0U, 1, "");
    fv(l,  sizeof l,  d->lux,          (d->valid_mask & SENS_BH1750)  != 0U, 0, "");    /* lux sin decimales */
    fv(tc, sizeof tc, d->control_temp, ctrl_ok, 1, "");
    fv(sp, sizeof sp, d->setpoint,     true, 1, "");        /* la consigna y el duty siempre son validos */
    fv(du, sizeof du, d->fan_duty,     true, 0, "");
    fv(nz, sizeof nz, d->noise_db,     (d->valid_mask & SENS_MIC)     != 0U, 1, "");

    /* ruido_db: vacio si el microfono no esta valido */
    snprintf(out, len, "%lu,%s,%u,%lu,%s,%s,%s,%s,%s,%s,%s,0x%02lX,%s,%s,%s,%s\r\n",
             (unsigned long)s_rec, ts, (unsigned)d->time_valid, (unsigned long)HAL_GetTick(),
             a, b, c, h, p, l, nz, (unsigned long)d->valid_mask,
             tc, ctrl_ok ? Ctrl_SourceName(d->control_source) : "", sp, du);
}

/* ------------------------------------------------------------------------- */
#if BRINGUP_FAN
/* Cambia la frecuencia del PWM del ventilador y la informa por consola */
static void fan_set_freq(uint32_t hz)
{
    Cooler_Status_t fs = Cooler_SetFrequency(&s_fan, hz);
    printf("\r\n[FAN] frecuencia = %lu Hz (%s)\r\n",
           (unsigned long)Cooler_GetFrequency(&s_fan), Cooler_StatusToString(fs));
}
#endif

/* ========================================================================== */
/*  7. INICIALIZACION DEL HARDWARE (estado INIT de la MEF)                    */
/* ========================================================================== */

/*
 * Se llama una sola vez desde st_init(). El orden importa:
 *   1. Consola: primero, para que todo printf posterior funcione.
 *   2. Ventilador: antes que nada mas, para que quede en 100 % (estado seguro)
 *      mientras el resto se inicializa.
 *   3. Tiempo y datos compartidos.
 *   4. Causa del reset.
 *   5. Sensores y RTC.
 *   6. SD, microfono, Bluetooth.
 *   7. Pantalla y encoder, que es lo mas lento (unos 3 s).
 * Las fallas no se resuelven aca: se anotan con Error_Report() y la MEF decide.
 */
/* ------------------------------------------------------------------------- */
void Bringup_HwInit(void)
{
    /* La consola va primero: todo printf posterior se encola en el driver (no bloquea) */
    UART_Driver_Init(&huart3);
    UART_Driver_StartReceive_IT();      /* empieza a recibir teclas por interrupcion */

#if BRINGUP_FAN
    /* Ventilador primero: arranca en 100 % (estado seguro) antes de cualquier otra inicializacion */
    /* El ultimo parametro (true) indica que la etapa de potencia invierte la senal (transistor NPN) */
    s_fan_st = Cooler_Init(&s_fan, &BRINGUP_FAN_TIM, BRINGUP_FAN_CH, true);
    Cooler_SetKickStart(&s_fan, 1500U);   /* de apagado a encendido: 100 % durante 1,5 s */
    Ctrl_Init(&s_fan);                    /* le pasa a la tarea de control el ventilador que debe mandar */
    s_fan_auto = (BRINGUP_CTRL != 0);
    if ((s_fan_st == COOLER_OK) && (BRINGUP_FAN_HZ != 0U)) {
        (void)Cooler_SetFrequency(&s_fan, BRINGUP_FAN_HZ);
        /* Busca la frecuencia inicial en la lista de la tecla f para que siga desde ahi */
        for (uint8_t i = 0U; i < (sizeof(k_fan_freq) / sizeof(k_fan_freq[0])); i++) {
            if (k_fan_freq[i] == BRINGUP_FAN_HZ) s_fan_fi = i;
        }
    }
#endif

    setvbuf(stdout, NULL, _IONBF, 0);     /* printf sin buffer: cada texto sale ya a la cola de la UART */
    Time_Init();
    Data_Init();

    printf("\r\n=== Datalogger STM32: bring-up RTC + SD + sensores ===\r\n");
    read_reset_cause();
    /* La causa tambien se guarda en los datos compartidos para que la muestre la pantalla */
    strncpy(Data_Edit()->reset_cause, s_reset_cause, sizeof(Data_Edit()->reset_cause) - 1U);
    printf("[SYS] causa de reset: %s, SYSCLK = %lu MHz\r\n",
           s_reset_cause, (unsigned long)(SystemCoreClock / 1000000U));
#if BRINGUP_FAN
    printf("[FAN] init: %s, duty 100 %%, %lu Hz\r\n", Cooler_StatusToString(s_fan_st),
           (unsigned long)Cooler_GetFrequency(&s_fan));
    /* Si el PWM no arranco, es una falla critica: la MEF reiniciara el sistema */
    if (s_fan_st != COOLER_OK) Error_Report(E_PWM_FAULT, SEV_CRITICAL, 0U);
#endif

    /* --- Sensores y RTC --- */
    /* Se le pasan a la tarea de adquisicion los perifericos que debe usar */
    AcqConfig_t cfg = { .hi2c = &hi2c1 };
#if ACQ_USE_DS18B20
    cfg.htim_1wire = &htim3;
    cfg.ow_port    = DS18B20_DQ_GPIO_Port;
    cfg.ow_pin     = DS18B20_DQ_Pin;
#endif
    Acq_Init(&cfg);

#if BRINGUP_SET_RTC
    DS3231_Time bt;
    if (build_time(&bt) && Acq_RtcSet(&bt)) {
        printf("[RTC] hora ajustada a la de compilacion\r\n");
    } else {
        printf("[RTC] no se pudo ajustar la hora\r\n");
    }
#endif

    char ts[24];
    Time_Format(ts, sizeof ts);
    printf("[RTC] hora: %s\r\n", ts);

    /* --- SD --- */
    /* Si no monta, el sistema sigue sin registro y Bringup_StepLog() reintenta mas adelante */
    s_sd_ok = sd_open();
    if (!s_sd_ok) {
        printf("[SD] modo sin registro: %u reintentos a los %u s y luego cada %u s\r\n",
               (unsigned)SD_RETRY_FAST_N, (unsigned)(SD_RETRY_FAST_MS / 1000U),
               (unsigned)(SD_RETRY_MS / 1000U));
    }

#if MIC_ENABLE
    (void)Mic_Init(&hadc1, &htim2);     /* arranca el ADC por timer con DMA circular */
#endif
#if BT_ENABLE
    (void)Bt_Init(&huart6);
#endif
    HMI_Init();   /* pantalla y encoder (bloquea ~3 s por la prueba de colores) */
}

/* ========================================================================== */
/*  8. SERVICIO POR VUELTA                                                    */
/* ========================================================================== */

/*
 * Bringup_Service() corre en CADA vuelta del while(1) (la llama MEF_Update()),
 * sin importar el estado de la MEF. Por eso la pantalla, el encoder y los
 * comandos siguen respondiendo mientras la MEF espera en IDLE. Todo lo que se
 * llama aca tiene que ser rapido y no bloquear.
 *
 * Despues de los servicios, si BRINGUP_FAN esta activo, procesa las teclas que
 * llegan por la consola (ver la tabla de teclas mas abajo).
 *
 * Teclas de consola:
 *   0 a 9    duty del ventilador de 0 a 90 % (pasa a modo manual)
 *   a        duty 100 %
 *   s        estado seguro (100 %)
 *   c        vuelve al control automatico por temperatura
 *   + / -    consigna +1 / -1 grado
 *   f        siguiente frecuencia de PWM de la lista
 *   h        frecuencia exacta en Hz (digitos y Enter)
 *   m        estado del microfono
 *   k        calibrar el microfono con un valor de referencia en dB
 *   b        estado del Bluetooth
 */
/* ------------------------------------------------------------------------- */
void Bringup_Service(void)
{
    UART_Driver_Process();   /* cada vuelta: re-arma RX y destraba TX si hace falta */
    Acq_Poll();              /* cada vuelta: avanza las maquinas de estado de los sensores */
    HMI_Poll();              /* cada vuelta: encoder y pantalla */
#if MIC_ENABLE
    Mic_Poll();              /* cada vuelta: ventanas de audio listas */
#endif
#if BT_ENABLE
    Bt_Poll();               /* cada vuelta: comandos recibidos por Bluetooth */
#endif
#if BRINGUP_FAN
    Cooler_Process(&s_fan);  /* cada vuelta: maneja el arranque asistido y el estado del ventilador */

    /* Captura de frecuencia sin Enter: se aplica 2 s despues del ultimo digito y se cancela a los 5 s sin digitos */
    if (s_fan_fentry) {
        if (Tick_Elapsed(s_fan_ftick, (s_fan_fdigits > 0U) ? 2000U : 5000U)) {
            s_fan_fentry = false;
            if (s_fan_fdigits > 0U) fan_set_freq(s_fan_fval);
            else                    printf("\r\n[FAN] captura de frecuencia cancelada\r\n");
        }
    }

#if MIC_ENABLE
    /* Lo mismo para la calibracion del microfono: 2 s despues del ultimo digito, u 8 s sin digitos */
    if (s_mic_entry && Tick_Elapsed(s_mic_tick, (s_mic_dig > 0U) ? 2000U : 8000U)) {
        s_mic_entry = false;
        if (s_mic_dig > 0U) {
            printf("\r\n[MIC] %s: offset = %d dB\r\n",
                   Mic_Calibrate((float)s_mic_val) ? "calibrado" : "sin medida aun", (int)Mic_GetOffset());
        } else {
            printf("\r\n[MIC] calibracion cancelada\r\n");
        }
    }
#endif

    /* Procesa todas las teclas pendientes en la cola de recepcion de la consola */
    uint8_t key;
    while (UART_Driver_ReadChar(&key) != 0U) {
#if MIC_ENABLE
        /* Modo "captura de dB": mientras esta activo, los digitos son el valor y no comandos */
        if (s_mic_entry) {                           /* dB de referencia: digitos y Enter (o espera 2 s) */
            if ((key >= '0') && (key <= '9')) {
                if (s_mic_dig < 3U) {                /* maximo 3 digitos (hasta 999 dB) */
                    s_mic_val = (s_mic_val * 10U) + (uint32_t)(key - '0');
                    s_mic_dig++;
                    s_mic_tick = HAL_GetTick();
                    printf("%c", (char)key);         /* eco del digito */
                }
            } else {
                s_mic_entry = false;
                if (((key == '\r') || (key == '\n')) && (s_mic_dig > 0U)) {
                    printf("\r\n[MIC] %s: offset = %d dB\r\n",
                           Mic_Calibrate((float)s_mic_val) ? "calibrado" : "sin medida aun", (int)Mic_GetOffset());
                } else {
                    printf("\r\n[MIC] calibracion cancelada\r\n");
                }
            }
            continue;                                /* esta tecla ya se uso: pasa a la siguiente */
        }
        if ((key == 'm') || (key == 'M')) { Mic_PrintStatus(); continue; }
        if ((key == 'k') || (key == 'K')) {
            /* Inicia la captura: se pone un sonido constante, se lee el valor en un sonometro y se tipea aca */
            s_mic_entry = true;
            s_mic_val   = 0U;
            s_mic_dig   = 0U;
            s_mic_tick  = HAL_GetTick();
            printf("[MIC] con el sonido de referencia constante, dB que marca el sonometro (Enter, o espera 2 s): ");
            continue;
        }
#endif
        /* Modo "captura de frecuencia": igual que el anterior pero para el PWM */
        if (s_fan_fentry) {                          /* captura de frecuencia: digitos y, opcional, Enter */
            if ((key >= '0') && (key <= '9')) {
                if (s_fan_fdigits < 6U) {            /* maximo 6 digitos */
                    s_fan_fval = (s_fan_fval * 10U) + (uint32_t)(key - '0');
                    s_fan_fdigits++;
                    s_fan_ftick = HAL_GetTick();
                    printf("%c", (char)key);
                }
            } else {                                 /* Enter aplica; cualquier otra tecla cancela */
                s_fan_fentry = false;
                if (((key == '\r') || (key == '\n')) && (s_fan_fdigits > 0U)) fan_set_freq(s_fan_fval);
                else printf("\r\n[FAN] captura de frecuencia cancelada\r\n");
            }
            continue;
        }

#if BT_ENABLE
        if ((key == 'b') || (key == 'B')) { Bt_PrintStatus(); continue; }
#endif
        /*
         * Teclas del ventilador. "known" vale true solo para las teclas que cambian el duty:
         * esas dejan el ventilador en modo manual. Las demas (f, c, +, -, h) ya imprimen su
         * propio mensaje, por eso ponen known = false y no se informa dos veces.
         */
        bool known = true;
        if ((key >= '0') && (key <= '9'))       (void)Cooler_SetDuty(&s_fan, (float)(key - '0') * 10.0f);
        else if ((key == 'a') || (key == 'A'))  (void)Cooler_SetDuty(&s_fan, 100.0f);
        else if ((key == 's') || (key == 'S'))  (void)Cooler_SafeState(&s_fan);
        else if ((key == 'f') || (key == 'F')) {     /* siguiente frecuencia de la lista, al instante */
            s_fan_fi = (uint8_t)((s_fan_fi + 1U) % (sizeof(k_fan_freq) / sizeof(k_fan_freq[0])));
            fan_set_freq(k_fan_freq[s_fan_fi]);
            known = false;                      /* ya informo */
        }
        else if ((key == 'c') || (key == 'C')) {     /* volver al control automatico */
            s_fan_auto = true;
            printf("[FAN] modo automatico (consigna %d C)\r\n", (int)(Data_Get()->setpoint + 0.5f));
            known = false;
        }
        else if ((key == '+') || (key == '=') || (key == '-')) {   /* consigna +1 / -1 C */
            /* '=' se acepta como '+' porque en el teclado la tecla + comparte lugar con = */
            float sp = Data_Get()->setpoint + (((key == '+') || (key == '=')) ? 1.0f : -1.0f);
            (void)Ctrl_SetSetpoint(sp);          /* limita al rango permitido */
            printf("[CTRL] consigna = %d C\r\n", (int)(Data_Get()->setpoint + 0.5f));
            known = false;
        }
        else if ((key == 'h') || (key == 'H')) {     /* frecuencia exacta en Hz */
            s_fan_fentry  = true;
            s_fan_fval    = 0U;
            s_fan_fdigits = 0U;
            s_fan_ftick   = HAL_GetTick();
            printf("[FAN] frecuencia en Hz (Enter, o espera 2 s): ");
            known = false;
        }
        else                                    known = false;
        if (known) {                            /* tecla de duty: pasa a manual */
            s_fan_auto = false;
            printf("[FAN] duty = %d %%%s (manual, c = automatico)\r\n", (int)(Cooler_GetDuty(&s_fan) + 0.5f),
                   Cooler_IsKicking(&s_fan) ? " (arranque asistido: 100 % primero)" : "");
        }
    }
#endif
    Time_Poll();     /* al final de cada vuelta: actualiza la base de tiempos (pulso de 1 s, etc.) */
}

/* ========================================================================== */
/*  9. ETAPAS POR SEGUNDO (las llama la MEF, una por vuelta)                  */
/* ========================================================================== */

/* ------------------------------------------------------------------------- */
/* Etapas por segundo de la MEF (task_mef.c): una por llamada                 */
/* ------------------------------------------------------------------------- */
static char     s_line[200];     /* el mismo registro va a la SD y al Bluetooth */
static char     s_ts[24];        /* timestamp del ciclo actual, texto */
static uint32_t s_acq_us;        /* duracion de la ultima adquisicion en microsegundos */
static uint32_t s_sd_us;         /* duracion de la ultima escritura en la SD en microsegundos */

/*
 * ADQUISICION: lo primero que corre en cada ciclo de 1 s.
 *  - Invierte LD1 una vez por ciclo: el LED cambia de estado cada segundo, y ese parpadeo
 *    es el "latido" que indica que el lazo principal sigue vivo.
 *  - Autochequea el PWM del ventilador; una falla es critica.
 *  - Lee los sensores con Task_Acquire() y mide cuanto tardo con el contador de ciclos.
 */
void Bringup_StepAcq(void)
{
    HAL_GPIO_TogglePin(LD1_GPIO_Port, LD1_Pin);   /* latido */
#if BRINGUP_FAN
    /* Detecta timer detenido o registros del PWM corruptos. Si falla: critica y ventilador al maximo */
    if (Cooler_SelfCheck(&s_fan) != COOLER_OK) {
        Error_Report(E_PWM_FAULT, SEV_CRITICAL, 0U);
        (void)Cooler_SafeState(&s_fan);
    }
#endif

    uint32_t t0;
    /* --- ADQUISICION --- */
    t0 = Time_Cycles();                             /* contador de ciclos del micro (DWT) */
    Task_Acquire();
    s_acq_us = Time_CyclesToUs(Time_Cycles() - t0);
    if (s_acq_us > s_acq_max_us) s_acq_max_us = s_acq_us;   /* guarda el peor caso */
}

/*
 * CONTROL: calcula el duty del ventilador, pero solo en modo automatico.
 * En modo manual (teclas o menu) el duty lo fijo el usuario y no se toca.
 */
void Bringup_StepControl(void)
{
#if BRINGUP_FAN
    if (s_fan_auto) Task_Control();
#endif
}

/*
 * REGISTRO: arma la linea CSV y la escribe en la SD.
 *
 * Tres casos posibles:
 *   a) SD montada y registro activo -> escribe. Cada SD_SYNC_EVERY registros hace f_sync.
 *      Si la escritura falla: se desmonta, se informa E_SD_WRITE y se reinician los reintentos.
 *   b) SD no montada, no expulsada por el usuario, y ya paso el tiempo de espera -> reintenta montar.
 *   c) Cualquier otro caso (expulsada, o registro en pausa) -> no hace nada.
 *
 * Al final actualiza el bit DEG_SD de la mascara de degradacion segun el estado de la SD,
 * lo que usan la pantalla y la MEF para saber si hay modo degradado.
 * La linea se arma SIEMPRE (aunque no haya SD) porque tambien se manda por Bluetooth.
 */
void Bringup_StepLog(void)
{
    uint32_t t0;
    const SharedData_t *d = Data_Get();
    Time_Format(s_ts, sizeof s_ts);                     /* hora del RTC, o ticks si no hay RTC valido */

    build_record(s_line, sizeof s_line, s_ts, d);       /* el mismo registro va a la SD y al Bluetooth */


    Wdg_Refresh();          /* la SD puede demorar: se refresca el watchdog antes y despues */
    /* --- REGISTRO --- */
    t0 = Time_Cycles();
    if (s_sd_ok && s_log_on) {
        bool ok = sd_write(s_line);
        if (ok) {
            s_rec++;
            if ((s_rec % SD_SYNC_EVERY) == 0U) ok = (f_sync(&s_file) == FR_OK);   /* grabado fisico cada 5 registros */
        }
        if (!ok) {
            Error_Report(E_SD_WRITE, SEV_RETRY, 0U);
            printf("[SD] error de escritura, paso a modo sin registro\r\n");
            sd_close();
            s_sd_fails    = 1U;                 /* falla en marcha: vuelven los reintentos rapidos */
            s_sd_last_try = HAL_GetTick();
        }
    } else if (!s_sd_ok && !s_sd_hold && Tick_Elapsed(s_sd_last_try, sd_retry_ms())) {
        printf("[SD] reintentando montaje...\r\n");
        s_sd_ok = sd_open();
        if (s_sd_ok) {                              /* recuperada: el error de escritura ya no esta vigente */
            /* Se limpia la bandera de error para que la pantalla no siga mostrando Err:SD_WRITE */
            SharedData_t *sd = Data_Edit();
            sd->error_flags &= ~(1UL << (unsigned)E_SD_WRITE);
            if (sd->last_error == (uint8_t)E_SD_WRITE) sd->last_error = (uint8_t)E_NONE;
        }
    }
    s_sd_us = Time_CyclesToUs(Time_Cycles() - t0);
    if (s_sd_ok) Data_Edit()->degraded_mask &= ~DEG_SD;   /* la HMI muestra el estado de la SD */
    else         Data_Edit()->degraded_mask |= DEG_SD;

    Wdg_Refresh();
}

/*
 * COMUNICACION: informa el resultado del ciclo.
 *  - Por la consola: una linea con las medidas, el estado de la SD, los tiempos de la
 *    adquisicion y de la SD, y contadores de diagnostico (ciclos perdidos, desbordes de TX).
 *  - Si el ventilador esta habilitado: una segunda linea con el estado del control.
 *  - Por Bluetooth: la misma linea CSV que se guardo en la SD.
 * La pantalla no se actualiza aca: HMI_Poll() lo hace aparte, cada 200 ms.
 */
void Bringup_StepComm(void)
{
    const SharedData_t *d = Data_Get();

    /* --- Consola --- */
    /* Los datos invalidos se muestran como "--" (en el CSV quedan vacios) */
    char a[12], b[12], c[12], h[12], p[12], l[12], nz[12];
    fv(nz, sizeof nz, d->noise_db, (d->valid_mask & SENS_MIC) != 0U, 0, "--");
    fv(a, sizeof a, d->temp_ds18b20, (d->valid_mask & SENS_DS18B20) != 0U, 1, "--");
    fv(b, sizeof b, d->temp_htu21,   (d->valid_mask & SENS_HTU21)   != 0U, 1, "--");
    fv(c, sizeof c, d->temp_bmp180,  (d->valid_mask & SENS_BMP180)  != 0U, 1, "--");
    fv(h, sizeof h, d->humidity,     (d->valid_mask & SENS_HTU21)   != 0U, 1, "--");
    fv(p, sizeof p, d->pressure,     (d->valid_mask & SENS_BMP180)  != 0U, 1, "--");
    fv(l, sizeof l, d->lux,          (d->valid_mask & SENS_BH1750)  != 0U, 0, "--");

    /*
     * Campos de diagnostico de la linea:
     *   V=     mascara de sensores validos      SD: estado y numero de registros
     *   adq=   ultima/peor duracion de ADQUISICION en us
     *   sd=    duracion de la ultima escritura en us
     *   perd=  ciclos de 1 s que se perdieron (el lazo no llego a tiempo)
     *   TXp=   caracteres de consola descartados por cola de transmision llena
     */
    printf("%s | T ds=%s htu=%s bmp=%s | H=%s | P=%s | L=%s | N=%s dB | V=0x%02lX | SD:%s #%lu | adq=%lu/%lu us sd=%lu us | perd=%lu TXp=%lu\r\n",
           s_ts, a, b, c, h, p, l, nz, (unsigned long)d->valid_mask,
           s_sd_ok ? "OK" : "--", (unsigned long)s_rec,
           (unsigned long)s_acq_us, (unsigned long)s_acq_max_us, (unsigned long)s_sd_us,
           (unsigned long)Time_Overruns1s(), (unsigned long)UART_Driver_GetTxOverflowCount());

#if BRINGUP_FAN
    char tc[12];
    fv(tc, sizeof tc, d->control_temp, d->control_source != CTRL_SRC_NONE, 1, "--");
    printf("    [CTRL] %s | T=%s (%s) | consigna=%d C | ventilador=%d %%%s\r\n",
           s_fan_auto ? "auto" : "manual", tc, Ctrl_SourceName(d->control_source),
           (int)(d->setpoint + 0.5f), (int)(Cooler_GetDuty(&s_fan) + 0.5f),
           Cooler_IsKicking(&s_fan) ? " (arranque)" : "");
#endif

#if BT_ENABLE
    /* Al final del ciclo: la transmision del driver es bloqueante */
    /* Cuando una app se conecta por primera vez, antes de los datos se le manda el encabezado de columnas */
    if (Bt_TakeNewConnection()) Bt_Send(LOG_HEADER);
    Bt_Send(s_line);
#endif
}

/* ========================================================================== */
/*  10. FUNCIONES DE APOYO PARA LA MEF Y EL MENU                              */
/* ========================================================================== */

/* Estado seguro del ventilador (100 %) para la MEF */
/* La MEF lo llama antes de un reinicio ordenado, y la tarea de control ante falta de temperatura */
void Bringup_FanSafe(void)
{
#if BRINGUP_FAN
    (void)Cooler_SafeState(&s_fan);
#endif
}

/* Deja salir la consola (cola del UART) antes de un RESET; refresca el IWDG */
/* Bloquea "ms" milisegundos a proposito: se usa solo justo antes de reiniciar, para que el mensaje
 * "falla critica: estado seguro y RESET" alcance a enviarse. Mientras espera sigue refrescando el watchdog. */
void Bringup_Flush(uint32_t ms)
{
    uint32_t t0 = HAL_GetTick();
    while ((HAL_GetTick() - t0) < ms) {
        UART_Driver_Process();      /* vacia la cola de transmision de la consola */
        Wdg_Refresh();
        HAL_Delay(1U);
    }
}

/* Interfaz historica: main.c sigue llamando a Bringup_Init() y Bringup_Run() */
/* main.c solo conoce estas dos funciones: Init prepara la MEF y Run se repite en el while(1) */
void Bringup_Init(void) { MEF_Init(); }
void Bringup_Run(void)  { MEF_Update(); }

/* ------------------------------------------------------------------------- */
/* --- Ventilador: lo usa el menu de la pantalla --- */

/* true si el ventilador esta en modo automatico (control por temperatura) */
bool Bringup_FanIsAuto(void)
{
    return s_fan_auto;
}

/* Vuelve al modo automatico */
void Bringup_FanAuto(void)
{
    s_fan_auto = true;
}

/* Pone un duty fijo (modo manual). Devuelve false si el ventilador no esta disponible o el valor es invalido. */
bool Bringup_FanManual(float duty_percent)
{
#if BRINGUP_FAN
    if (s_fan_st != COOLER_OK) return false;
    s_fan_auto = false;
    return (Cooler_SetDuty(&s_fan, duty_percent) == COOLER_OK);
#else
    (void)duty_percent;
    return false;
#endif
}

/* ---- Control de la SD desde el menu ---- */
/* Consultas de estado: las usan la pantalla y la MEF */
bool Bringup_SdIsOk(void)      { return s_sd_ok; }
bool Bringup_SdIsHeld(void)    { return s_sd_hold; }
bool Bringup_LogIsOn(void)     { return s_log_on; }
uint32_t Bringup_SdRecords(void) { return s_rec; }

/* Pausa o reanuda el registro sin desmontar la tarjeta */
void Bringup_LogSet(bool on)
{
    s_log_on = on;
    printf("[SD] registro %s\r\n", on ? "activado" : "en pausa");
}

/* Cierra el archivo y desmonta: despues se puede sacar la tarjeta sin perder datos */
/* s_sd_hold = true evita que Bringup_StepLog() intente montarla de nuevo mientras se la retira */
void Bringup_SdEject(void)
{
    s_sd_hold = true;
    if (s_sd_ok) {
        (void)f_sync(&s_file);      /* graba lo pendiente antes de cerrar */
        sd_close();
    }
    printf("[SD] expulsada: ya se puede retirar la tarjeta\r\n");
}

/* Vuelve a montar de inmediato (en el proximo ciclo de registro) */
/* No monta en esta llamada: deja el reintento "vencido" para que lo haga Bringup_StepLog() en el
 * proximo ciclo. Asi el montaje (que puede demorar) corre dentro de la etapa REGISTRO y su presupuesto. */
void Bringup_SdMount(void)
{
    s_sd_hold     = false;
    s_sd_fails    = SD_RETRY_FAST_N + 1U;           /* periodo de reintento normal */
    s_sd_last_try = HAL_GetTick() - SD_RETRY_MS;    /* ya vencido: intenta ahora */
    printf("[SD] montando...\r\n");
}
