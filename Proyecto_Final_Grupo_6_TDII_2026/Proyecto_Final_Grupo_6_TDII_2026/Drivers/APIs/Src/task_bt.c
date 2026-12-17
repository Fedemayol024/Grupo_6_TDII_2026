/**
 * @file task_bt.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación del enlace Bluetooth: recepción de comandos, respuestas y estado del enlace.
 * @details Arma las líneas que llegan del HC-05 byte a byte, interpreta los comandos PING, GET, SP=,
 *          FAN= y TIME=, responde "OK ..." o "ERR ...", detecta cuándo hay enlace y entrega a la
 *          aplicación las funciones para transmitir líneas de datos. Todo el archivo se compila solo si
 *          BT_ENABLE vale 1.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Capas
 *  -----
 *  Este archivo es la "tarea" Bluetooth: decide que hacer con lo que llega. El trabajo fino con la
 *  UART (buffer circular de recepcion, envio, pin STATE) lo hace el driver bt_STM32.
 *
 *  Recepcion (entrada)
 *  -------------------
 *    1. La interrupcion de la UART deja cada byte en un buffer del driver (Bt_RxCallback).
 *    2. Bt_Poll() corre en cada vuelta del lazo, saca hasta 64 bytes y se los pasa a feed().
 *    3. feed() va armando una linea en s_line hasta encontrar CR o LF.
 *    4. Con la linea completa llama a exec(), que reconoce el comando y llama a reply().
 *
 *  Comandos reconocidos (no distinguen mayusculas)
 *  -----------------------------------------------
 *      PING                      -> OK PONG
 *      GET                       -> OK <hora> tc=.. fuente=.. sp=.. fan=.. modo=.. ruido=..
 *      SP=<grados>               -> OK SP=<n> (la consigna se limita al rango permitido)
 *      FAN=AUTO | FAN=<0..100>   -> OK FAN=AUTO | OK FAN=<n>
 *      TIME=aaaa-mm-dd hh:mm:ss  -> OK TIME (pone en hora el DS3231)
 *    Un comando mal escrito o con un valor invalido responde ERR con la forma correcta.
 *
 *  Como se reconoce el enlace
 *  --------------------------
 *    - Con pin STATE del HC-05 (etiqueta BT_STATE en CubeMX): lo informa el driver.
 *    - Sin ese pin: se considera que hay enlace si llego algun byte hace menos de
 *      BT_RX_LINK_TIMEOUT_MS. Por eso la app tiene que mandar PING o GET cada pocos segundos.
 *    Al pasar de "sin enlace" a "con enlace" se levanta una bandera (Bt_TakeNewConnection) que la
 *    aplicacion usa para mandar de nuevo el encabezado del CSV.
 *
 *  Transmision
 *  -----------
 *  El envio del driver es bloqueante: mientras sale una linea el lazo principal espera. El peor
 *  tiempo medido se guarda en s_tx_max_ms y se muestra en Bt_PrintStatus().
 * ============================================================================
 */


#include "task_bt.h"

#if BT_ENABLE

#include "bt_STM32.h"
#include "shared_data.h"
#include "error_mgr.h"
#include "time_service.h"
#include "task_ctrl.h"
#include "task_acq.h"
#include "bringup.h"
#include "fmt_util.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Estado del modulo ----
 *   s_bt        manejador del driver bt_STM32
 *   s_up        enlace activo en la ultima vuelta (se usa para detectar el flanco)
 *   s_new_conn  se establecio un enlace nuevo y todavia no se aviso a la aplicacion
 *   s_ever_rx   llego algun byte desde que arranco (solo para el caso sin pin STATE)
 *   s_last_rx   instante del ultimo byte recibido
 *   s_poll_t    instante de la ultima revision del driver (cada 100 ms)
 *   s_tx_max_ms envio mas lento observado; s_tx_err envios con error
 *   s_cmd_ok / s_cmd_err   comandos respondidos con OK / con ERR
 *   s_line, s_len   linea en construccion y su largo
 *   s_skip      la linea actual es demasiado larga y se descarta entera
 *   s_ready     el driver arranco bien */
static BT_Handler_t s_bt;
static bool         s_up;
static bool         s_new_conn;
static bool         s_ever_rx;
static uint32_t     s_last_rx;
static uint32_t     s_poll_t;
static uint32_t     s_tx_max_ms;
static uint32_t     s_tx_err;
static uint32_t     s_cmd_ok;
static uint32_t     s_cmd_err;
static char         s_line[BT_LINE_MAX];
static uint8_t      s_len;
static bool         s_skip;
static bool         s_ready;

/* ------------------------------------------------------------------------- */
/* ---- link_up ----
 * Devuelve true si hay enlace con la app. Con pin STATE se lo pregunta al driver; sin el, hay enlace
 * si llego algun byte hace menos de BT_RX_LINK_TIMEOUT_MS. Cual de las dos se usa lo decide, al
 * compilar, la existencia de la etiqueta BT_STATE_Pin en CubeMX. */
static bool link_up(void)
{
#if defined(BT_STATE_Pin)
    return BT_IsConnected(&s_bt);
#else
    return s_ever_rx && !Tick_Elapsed(s_last_rx, BT_RX_LINK_TIMEOUT_MS);
#endif
}

/* ---- tx ----
 * Envia un texto por el driver (bloqueante) y mide cuanto tardo para guardar el peor caso. Si el envio
 * falla por algo distinto de "desconectado", cuenta el error y reporta E_BT_TIMEOUT (no critico). Un
 * envio sin enlace no es error: simplemente no hay nadie escuchando. */
static void tx(const char *s)
{
    uint32_t t0 = HAL_GetTick();
    BT_Status_t st = BT_SendString(&s_bt, s);
    uint32_t dt = (uint32_t)(HAL_GetTick() - t0);
    if (dt > s_tx_max_ms) s_tx_max_ms = dt;

    if ((st != BT_OK) && (st != BT_DISCONNECTED)) {
        s_tx_err++;
        Error_Report(E_BT_TIMEOUT, SEV_NONCRITICAL, 0U);
    }
}

/* ---- Bt_Send ----
 * Envia una linea de datos a la app, pero solo si el modulo esta listo, la linea existe y hay enlace;
 * si no, la descarta en silencio. Es la funcion que usa el registro para mandar el CSV. */
void Bt_Send(const char *line)
{
    if (!s_ready || (line == NULL) || !link_up()) return;
    tx(line);
}

/* ---- reply ----
 * Arma y envia la respuesta a un comando: "OK <msg>" o "ERR <msg>", terminada en CR LF. Si msg esta
 * vacio no deja el espacio sobrante. Cuenta el comando como bueno o malo. */
static void reply(bool ok, const char *msg)
{
    char out[160];
    snprintf(out, sizeof out, "%s%s%s\r\n", ok ? "OK" : "ERR", (msg[0] != '\0') ? " " : "", msg);
    if (ok) s_cmd_ok++; else s_cmd_err++;
    tx(out);
}

/* ------------------------------------------------------------------------- */
/* Comandos                                                                  */
/* ------------------------------------------------------------------------- */
/* ---- starts ----
 * Dice si el texto s empieza con prefix, sin distinguir mayusculas (prefix debe estar en mayusculas).
 * Solo compara el comienzo: lo que venga despues del prefijo no se mira, asi que por ejemplo
 * "PINGxyz" se toma como PING. */
static bool starts(const char *s, const char *prefix)    /* prefix en mayusculas */
{
    while (*prefix != '\0') {
        if ((char)toupper((unsigned char)*s) != *prefix) return false;
        s++;
        prefix++;
    }
    return true;
}

/* ---- day_of_week ----
 * Calcula el dia de la semana (1 = lunes ... 7 = domingo) de una fecha, como lo pide el DS3231.
 * Usa un metodo de tabla (Sakamoto): enero y febrero se cuentan como parte del anio anterior, se
 * obtiene 0 = domingo y al final se corre el resultado para que el lunes sea 1. */
static uint8_t day_of_week(int y, int m, int d)           /* 1 = lunes ... 7 = domingo */
{
    static const uint8_t t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y -= 1;
    int w = (y + (y / 4) - (y / 100) + (y / 400) + t[m - 1] + d) % 7;   /* 0 = domingo */
    return (uint8_t)(((w + 6) % 7) + 1);
}

/* ---- valid_date ----
 * Comprueba que la fecha y la hora existan: anio 2000..2099, mes 1..12, dia segun el mes (con anio
 * bisiesto para febrero), hora 0..23, minutos y segundos 0..59. */
static bool valid_date(int y, int mo, int d, int h, int mi, int s)
{
    static const uint8_t dim[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if ((y < 2000) || (y > 2099) || (mo < 1) || (mo > 12)) return false;
    int max_d = dim[mo - 1];
    if ((mo == 2) && (((y % 4) == 0) && (((y % 100) != 0) || ((y % 400) == 0)))) max_d = 29;
    return (d >= 1) && (d <= max_d) && (h >= 0) && (h < 24) && (mi >= 0) && (mi < 60) && (s >= 0) && (s < 60);
}

/* ---- cmd_get ----
 * Responde al comando GET con una linea de estado: hora, temperatura de control, de que sensor
 * viene, consigna, duty del ventilador (redondeado), modo (auto o manual) y ruido. Los datos
 * que no son validos salen como "--". */
static void cmd_get(void)
{
    const SharedData_t *d = Data_Get();
    char ts[24], tc[12], sp[12], nz[12];
    Time_Format(ts, sizeof ts);
    Fmt_Fixed(tc, sizeof tc, d->control_temp, d->control_source != CTRL_SRC_NONE, 1, "--");
    Fmt_Fixed(sp, sizeof sp, d->setpoint, true, 0, "--");
    Fmt_Fixed(nz, sizeof nz, d->noise_db, (d->valid_mask & SENS_MIC) != 0U, 0, "--");

    char msg[144];
    snprintf(msg, sizeof msg, "%s tc=%s fuente=%s sp=%s fan=%d modo=%s ruido=%s", ts, tc,
             (d->control_source != CTRL_SRC_NONE) ? Ctrl_SourceName(d->control_source) : "ninguna",
             sp, (int)(d->fan_duty + 0.5f), Bringup_FanIsAuto() ? "auto" : "manual", nz);
    reply(true, msg);
}

/* ---- exec ----
 * Interpreta una linea completa y ejecuta el comando. Ignora los espacios iniciales.
 *   PING   responde PONG.
 *   GET    llama a cmd_get().
 *   SP=    convierte el numero con strtof y llama a Ctrl_SetSetpoint, que lo limita al rango
 *          permitido; la respuesta informa el valor que quedo realmente. Solo es ERR si no hay
 *          numero o el valor es NaN.
 *   FAN=   AUTO devuelve el ventilador al control automatico; un numero 0..100 lo pone en manual con
 *          ese duty. Fuera de rango o no numerico responde ERR.
 *   TIME=  lee aaaa-mm-dd hh:mm:ss (entre fecha y hora acepta un caracter cualquiera), valida la
 *          fecha, arma la estructura del DS3231 y la escribe con Acq_RtcSet. La respuesta es ERR si la
 *          fecha es invalida o si el RTC no quedo confiable.
 * Cualquier otra cosa responde con la lista de comandos. */
static void exec(const char *cmd)
{
    while (*cmd == ' ') cmd++;

    if (starts(cmd, "PING")) {
        reply(true, "PONG");
    } else if (starts(cmd, "GET")) {
        cmd_get();
    } else if (starts(cmd, "SP=")) {
        char *end = NULL;
        float v = strtof(cmd + 3, &end);
        if ((end == (cmd + 3)) || !Ctrl_SetSetpoint(v)) {
            reply(false, "SP=<grados>");
        } else {
            char msg[16];
            snprintf(msg, sizeof msg, "SP=%d", (int)(Data_Get()->setpoint + 0.5f));
            reply(true, msg);
        }
    } else if (starts(cmd, "FAN=")) {
        const char *a = cmd + 4;
        if (starts(a, "AUTO")) {
            Bringup_FanAuto();
            reply(true, "FAN=AUTO");
        } else {
            char *end = NULL;
            long v = strtol(a, &end, 10);
            if ((end == a) || (v < 0) || (v > 100) || !Bringup_FanManual((float)v)) {
                reply(false, "FAN=AUTO|0..100");
            } else {
                char msg[16];
                snprintf(msg, sizeof msg, "FAN=%d", (int)v);
                reply(true, msg);
            }
        }
    } else if (starts(cmd, "TIME=")) {
        int y, mo, d, h, mi, s;
        if ((sscanf(cmd + 5, "%d-%d-%d%*c%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) || !valid_date(y, mo, d, h, mi, s)) {
            reply(false, "TIME=aaaa-mm-dd hh:mm:ss");
        } else {
            DS3231_Time t;
            t.seconds      = (uint8_t)s;
            t.minutes      = (uint8_t)mi;
            t.hours        = (uint8_t)h;
            t.day_of_week  = day_of_week(y, mo, d);
            t.day_of_month = (uint8_t)d;
            t.month        = (uint8_t)mo;
            t.year         = (uint8_t)(y - 2000);
            bool ok = Acq_RtcSet(&t);
            reply(ok, ok ? "TIME" : "RTC no confiable");
        }
    } else {
        reply(false, "comando: PING GET SP= FAN= TIME=");
    }
}

/* ---- feed ----
 * Recibe un caracter por vez y arma la linea. CR o LF cierran la linea: si tiene contenido y no
 * estaba marcada para descartar, se le agrega el fin de texto y se ejecuta. Si la linea supera BT_LINE_MAX - 1
 * caracteres se marca s_skip y se descarta completa al llegar su fin, para no ejecutar un comando
 * cortado por la mitad. Una linea vacia (por ejemplo el LF de un CR LF) se ignora. */
static void feed(char c)
{
    if ((c == '\r') || (c == '\n')) {
        if ((s_len > 0U) && !s_skip) {
            s_line[s_len] = '\0';
            exec(s_line);
        }
        s_len  = 0U;
        s_skip = false;
        return;
    }
    if (s_len < (BT_LINE_MAX - 1U)) s_line[s_len++] = c;
    else                            s_skip = true;          /* linea demasiado larga: se descarta entera */
}

/* ------------------------------------------------------------------------- */
/* ---- Bt_Init ----
 * Arranca el driver sobre la UART del modulo (HC-05). Si falla, avisa, reporta E_INIT_PERIPH, marca
 * DEG_BT y devuelve false: el resto del sistema sigue sin Bluetooth. Si arranca, configura el pin
 * STATE cuando existe, borra DEG_BT y muestra a cuantos baudios trabaja y cuanto bloquea cada
 * registro de unos 140 bytes (10 bits por byte). */
bool Bt_Init(UART_HandleTypeDef *huart)
{
    s_ready = false;
    if (BT_Init(&s_bt, huart, BT_TYPE_HC05, BT_TX_TIMEOUT_MS) != BT_OK) {
        printf("[BT] no arranca la recepcion en la UART del modulo\r\n");
        Error_Report(E_INIT_PERIPH, SEV_NONCRITICAL, 0U);
        Data_Edit()->degraded_mask |= DEG_BT;
        return false;
    }
#if defined(BT_STATE_Pin)
    (void)BT_ConfigStatePin(&s_bt, BT_STATE_GPIO_Port, BT_STATE_Pin);
    (void)BT_SetStateDebounce(&s_bt, BT_STATE_DEBOUNCE_MS);
    printf("[BT] pin STATE configurado\r\n");
#else
    printf("[BT] sin pin STATE: hay enlace si llega algun byte (la app debe mandar PING/GET)\r\n");
#endif
    s_ready    = true;
    s_poll_t   = HAL_GetTick();
    Data_Edit()->degraded_mask &= ~DEG_BT;

    uint32_t baud = huart->Init.BaudRate;
    printf("[BT] listo a %lu baudios: cada registro bloquea ~%lu ms\r\n",
           (unsigned long)baud, (unsigned long)((140UL * 10UL * 1000UL) / ((baud != 0U) ? baud : 1U)));
    return true;
}

/* ---- Bt_Poll ----
 * Se llama en cada vuelta del lazo principal. Cada 100 ms le pide al driver que revise y rearme la
 * recepcion. Despues lee los bytes disponibles (como mucho 64 por vuelta, para no acaparar el lazo)
 * y se los pasa a feed(). Al final actualiza el estado del enlace y levanta s_new_conn en el flanco
 * "sin enlace" -> "con enlace". */
void Bt_Poll(void)
{
    if (!s_ready) return;

    if (Tick_Elapsed(s_poll_t, 100U)) {
        s_poll_t = HAL_GetTick();
        (void)BT_CheckAndRecover(&s_bt);
    }

    int16_t c;
    uint8_t n = 0U;
    while ((c = BT_ReadChar(&s_bt)) != -1) {
        s_last_rx = HAL_GetTick();
        s_ever_rx = true;
        feed((char)c);
        if (++n >= 64U) break;                    /* no acaparar el lazo */
    }

    bool up = link_up();
    if (up && !s_up) s_new_conn = true;
    s_up = up;
}

/* ---- Bt_TakeNewConnection ----
 * Devuelve true una sola vez por enlace nuevo: lee la bandera y la borra en el mismo paso. */
bool Bt_TakeNewConnection(void)
{
    bool r = s_new_conn;
    s_new_conn = false;
    return r;
}

/* Hay enlace segun la ultima vuelta de Bt_Poll (y el modulo esta listo) */
bool Bt_IsLinked(void) { return s_ready && s_up; }

/* ---- Bt_PrintStatus ----
 * Imprime por consola el estado del modulo: activo o inactivo, enlace, comandos buenos y malos,
 * envio mas lento, errores de envio y bytes que se perdieron en la recepcion. */
void Bt_PrintStatus(void)
{
    printf("[BT] %s enlace=%s | cmds ok=%lu err=%lu | tx max=%lu ms err=%lu | rx perdidos=%lu\r\n",
           s_ready ? "activo" : "INACTIVO", s_up ? "SI" : "no",
           (unsigned long)s_cmd_ok, (unsigned long)s_cmd_err,
           (unsigned long)s_tx_max_ms, (unsigned long)s_tx_err,
           (unsigned long)BT_GetRxOverflowCount(&s_bt));
}

/* ---- Bt_RxCallback y Bt_ErrorCallback ----
 * Los llama bsp_callbacks.c desde las interrupciones de la UART. Solo actuan si la UART que
 * interrumpio es la del modulo Bluetooth; asi una interrupcion de otra UART no los afecta. */
void Bt_RxCallback(UART_HandleTypeDef *huart)
{
    if ((s_bt.huart != NULL) && (huart == s_bt.huart)) BT_RxISR_Callback(&s_bt);
}

void Bt_ErrorCallback(UART_HandleTypeDef *huart)
{
    if ((s_bt.huart != NULL) && (huart == s_bt.huart)) BT_ErrorISR_Callback(&s_bt);
}

#endif /* BT_ENABLE */
