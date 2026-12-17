/**
 * @file task_hmi.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación de la interfaz de usuario: páginas de la pantalla TFT, menú y manejo del encoder.
 * @details Dibuja tres páginas de información (Ambiente, Luz y ruido, Estado), un menú de opciones y las
 *          pantallas de edición (consigna, ventilador, fecha y hora). Se maneja con un solo encoder KY-040
 *          con pulsador. Solo redibuja los campos de pantalla que cambiaron.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Modos de la interfaz (hmi_mode_t)
 *  ---------------------------------
 *      HMI_VIEW      vista normal: tres paginas que se cambian girando
 *      HMI_EDIT      edicion de la consigna
 *      HMI_MENU      menu de opciones
 *      HMI_FAN       eleccion del ventilador (Auto o 0..100 %)
 *      HMI_DT        edicion de fecha y hora, campo por campo
 *      HMI_INFO      pantalla "Sistema" (reset, tiempo activo, registros, errores)
 *      HMI_CONFIRM   confirmacion de reinicio
 *
 *  Entradas y que hacen en cada modo
 *  ---------------------------------
 *    Giro        VIEW: cambia de pagina | EDIT: consigna +/-1 C | MENU: mueve la seleccion |
 *                FAN: elige el valor | DT: cambia el campo
 *    Clic corto  VIEW: entra a editar | EDIT: confirma | MENU: ejecuta la opcion | FAN: aplica |
 *                DT: pasa al campo siguiente (en el ultimo aplica) | INFO: vuelve | CONFIRM: reinicia
 *    Clic largo  VIEW: abre el menu | EDIT: cancela y restaura la consigna | MENU: vuelve a la vista |
 *                el resto: vuelve al menu sin aplicar
 *    Inactividad EDIT: 30 s y cancela | cualquier otro modo que no sea VIEW: 60 s y vuelve a la vista
 *
 *  Como se maneja el encoder
 *  -------------------------
 *  Las interrupciones externas del encoder llegan a HMI_EncoderIRQ(), que se las pasa al driver; el
 *  driver va acumulando la posicion y detecta el apretado del pulsador. HMI_Poll() solo consulta ese
 *  resultado: lee la posicion acumulada, la compara con la ultima leida (la diferencia es el giro) y
 *  mira el pulsador. La distincion entre clic corto y largo la hace HMI_Poll midiendo cuanto tiempo
 *  se mantiene apretado.
 *
 *  Como se dibuja sin parpadeo
 *  ---------------------------
 *  Cada texto de pantalla tiene un "casillero" (slot_t) que recuerda lo ultimo dibujado. put() solo
 *  manda el texto a la pantalla si cambio el texto o sus colores. Los textos se rellenan con espacios
 *  hasta un ancho fijo, asi el nuevo texto pisa al anterior sin borrar la pantalla. Un redibujado
 *  completo (s_need_full) se hace solo al cambiar de pagina o de modo.
 *
 *  Cuando se redibuja
 *  ------------------
 *  HMI_Poll llama a render() cuando hubo una accion del usuario o cuando vence el periodo de 200 ms
 *  (Time_Take200ms), de modo que los valores en pantalla se actualizan cinco veces por segundo.
 * ============================================================================
 */


#include "task_hmi.h"
#include "shared_data.h"
#include "error_mgr.h"
#include "time_service.h"
#include "task_ctrl.h"
#include "fmt_util.h"
#include "bringup.h"
#include "task_acq.h"
#include <tft_st7735_STM32.h>
#include <encoder_ky040_STM32.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* SPI5 lo genera CubeMX; es el bus de la pantalla */
extern SPI_HandleTypeDef hspi5;

/* ------------------------------------------------------------------------- */
/* Configuracion                                                             */
/* ------------------------------------------------------------------------- */
#ifndef HMI_TFT_ROTATION
#define HMI_TFT_ROTATION   2
#endif
#ifndef HMI_SPLASH_MS
#define HMI_SPLASH_MS       2500U    /* duracion de la prueba de colores al arrancar */
#endif
#ifndef HMI_ENC_INVERT
#define HMI_ENC_INVERT      0        /* 1 invierte el sentido de giro */
#endif

/* Tiempos y tamanos de la interfaz:
 *   LONG_PRESS    pulsador apretado este tiempo = clic largo
 *   CLICK_MIN     tiempo minimo apretado para contar como clic (filtra rebotes)
 *   EDIT_TIMEOUT  inactividad que cancela la edicion de la consigna
 *   PAGES         cantidad de paginas de la vista normal
 *   MENU_TIMEOUT  inactividad que cierra el menu y sus pantallas
 *   FAN_STEP      paso del ventilador en % al elegirlo a mano */
#define HMI_LONG_PRESS_MS   800U
#define HMI_CLICK_MIN_MS    30U
#define HMI_EDIT_TIMEOUT_MS 30000U
#define HMI_PAGES           3
#define HMI_MENU_TIMEOUT_MS 60000U
#define HMI_FAN_STEP        5          /* % por paso al elegir el ventilador a mano */

/* Colores (formato 565 de la pantalla). C_HDR_ED es el color del encabezado cuando se esta editando */
#define C_BG      TFT_BLACK
#define C_TEXT    TFT_WHITE
#define C_DIM     color565(150, 150, 150)
#define C_HDR     color565(0, 0, 140)
#define C_HDR_ED  color565(190, 110, 0)
#define C_OK      TFT_GREEN
#define C_WARN    TFT_YELLOW
#define C_BAD     TFT_RED
#define C_INFO    TFT_CYAN

/* ------------------------------------------------------------------------- */
/* Estado                                                                    */
/* ------------------------------------------------------------------------- */
/* Modos de la interfaz; ver la descripcion general */
typedef enum { HMI_VIEW = 0, HMI_EDIT, HMI_MENU, HMI_FAN, HMI_DT, HMI_INFO, HMI_CONFIRM } hmi_mode_t;

/* Opciones del menu (una por linea: S_L0..S_L6) */
enum { M_FAN, M_LOG, M_SDEJ, M_TIME, M_INFO, M_RESET, M_EXIT, M_COUNT };
#define FAN_IDX_MAX   (100 / HMI_FAN_STEP + 1)     /* 0 = Auto, 1..N = 0..100 % */

/* Variables del menu y de las pantallas de edicion:
 *   s_cur       opcion del menu seleccionada
 *   s_fan_idx   valor elegido en la pantalla del ventilador (0 = Auto, 1..21 = 0..100 % de 5 en 5)
 *   s_dt[]      fecha y hora en edicion: anio, mes, dia, hora, minuto, segundo
 *   s_dt_f      campo de s_dt[] que se esta editando */
static int               s_cur;            /* opcion del menu seleccionada */
static int               s_fan_idx;
static int               s_dt[6];          /* anio, mes, dia, hora, minuto, segundo */
static int               s_dt_f;           /* campo que se esta editando */

/* Encoder. s_enc_ready impide que la interrupcion toque el encoder antes de inicializarlo, y es
 * volatile porque la escribe el lazo principal y la lee la interrupcion. */
static KY040_t           s_enc;
static volatile bool     s_enc_ready;      /* la ISR no toca el encoder hasta que este inicializado */
static bool              s_ready;

/* Estado de la interfaz:
 *   s_mode, s_page   modo actual y pagina de la vista normal
 *   s_need_full      pedir un redibujado completo
 *   s_last_pos       ultima posicion del encoder leida (para calcular el giro)
 *   s_sp_backup      consigna antes de editar, para restaurarla si se cancela
 *   s_last_act       instante de la ultima accion del usuario (para los tiempos de inactividad) */
static hmi_mode_t        s_mode;
static int               s_page;
static bool              s_need_full;      /* redibujar todo (cambio de pagina o de modo) */
static int32_t           s_last_pos;
static float             s_sp_backup;
static uint32_t          s_last_act;

/* Pulsador: s_press_active = hay un apretado en curso que todavia no se resolvio como corto o largo;
 * s_wait_release = ya se resolvio un clic largo y se ignora el pulsador hasta que lo suelten;
 * s_press_t0 = instante en que se apreto. */
static bool              s_press_active;
static bool              s_wait_release;
/* Diagnostico del encoder: con 1 imprime una linea [ENC] por consola cuando llegan interrupciones */
#ifndef HMI_DEBUG_ENC
#define HMI_DEBUG_ENC 1   /* 1 = imprime [ENC] por consola al haber interrupciones; poner 0 al terminar */
#endif
static uint32_t          s_dbg_t;
static uint32_t          s_press_t0;

/* Cada casillero (slot) corresponde a un texto fijo de la pantalla. Los nombres S_L0..S_L6 son las
 * lineas de las paginas y del menu, S_F0..S_F3 las cuatro etiquetas de sensores de la pagina Estado,
 * y S_TIME, S_PAGE, S_SDLED y S_FOOT las partes del encabezado y el pie. */
/* Cache de lo que hay en pantalla: solo se redibuja lo que cambia */
enum { S_TIME, S_PAGE, S_SDLED, S_FOOT, S_L0, S_L1, S_L2, S_L3, S_L4, S_L5, S_L6, S_F0, S_F1, S_F2, S_F3, S_COUNT };
typedef struct { char s[24]; uint16_t fg; uint16_t bg; bool valid; } slot_t;
static slot_t s_slot[S_COUNT];

/* ------------------------------------------------------------------------- */
/* Dibujo                                                                    */
/* ------------------------------------------------------------------------- */
/* ---- invalidate_all ----
 * Marca todos los casilleros como "no dibujados" para que el proximo render los dibuje de nuevo.
 * Se usa despues de borrar la pantalla. */
static void invalidate_all(void)
{
    for (int i = 0; i < S_COUNT; i++) s_slot[i].valid = false;
}

/* ---- put ----
 * Escribe un texto en la pantalla solo si cambio respecto de lo que ya hay en ese casillero (texto o
 * colores). Despues de escribir, recuerda lo dibujado. Es la funcion que evita redibujar todo. */
static void put(int id, uint16_t x, uint16_t y, const char *str, FontDef font, uint16_t fg, uint16_t bg)
{
    slot_t *sl = &s_slot[id];
    if (sl->valid && (sl->fg == fg) && (sl->bg == bg) && (strncmp(sl->s, str, sizeof sl->s) == 0)) return;

    tft_st7735_WriteString(x, y, str, font, fg, bg);
    strncpy(sl->s, str, sizeof sl->s - 1U);
    sl->s[sizeof sl->s - 1U] = '\0';
    sl->fg = fg;
    sl->bg = bg;
    sl->valid = true;
}

/* Copia src en out, la recorta o la rellena con espacios hasta width (para pisar el texto anterior) */
static void fit(char *out, size_t n, size_t width, const char *src)
{
    size_t i = 0U;
    if (width >= n) width = n - 1U;
    for (; (i < width) && (src[i] != '\0'); i++) out[i] = src[i];
    for (; i < width; i++) out[i] = ' ';
    out[width] = '\0';
}

/* ---- putf ----
 * Igual que put pero con formato tipo printf. El texto se arma en un buffer, se recorta o se rellena
 * con espacios hasta "width" caracteres (para pisar el texto anterior) y recien entonces se dibuja. */
static void putf(int id, uint16_t x, uint16_t y, size_t width, FontDef font, uint16_t fg, uint16_t bg,
                 const char *fmt, ...)
{
    char tmp[48];
    char line[24];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    fit(line, sizeof line, width, tmp);
    put(id, x, y, line, font, fg, bg);
}

/* ------------------------------------------------------------------------- */
/* ---- splash ----
 * Prueba de la pantalla al arrancar: marco blanco de 1 pixel (si falta algun lado, los offsets del
 * panel estan mal) y tres barras de color con su nombre (si el nombre no coincide con el color,
 * hay que invertir RGB/BGR). Bloquea HMI_SPLASH_MS con HAL_Delay. */
static void splash(void)
{
    tft_st7735_FillScreen(TFT_BLACK);

    /* Bordes de 1 px: deben verse los cuatro lados completos (verifica los offsets del panel) */
    tft_st7735_FillRectangle(0, 0, 128, 1, TFT_WHITE);
    tft_st7735_FillRectangle(0, 127, 128, 1, TFT_WHITE);
    tft_st7735_FillRectangle(0, 0, 1, 128, TFT_WHITE);
    tft_st7735_FillRectangle(127, 0, 1, 128, TFT_WHITE);

    tft_st7735_WriteString(8, 10, "Datalogger STM32", Font_7x10, TFT_YELLOW, TFT_BLACK);

    /* Barras de color con su nombre: si el texto no coincide con el color, hay que invertir RGB/BGR */
    tft_st7735_FillRectangle(8, 34, 112, 22, TFT_RED);
    tft_st7735_WriteString(12, 40, "ROJO", Font_7x10, TFT_WHITE, TFT_RED);
    tft_st7735_FillRectangle(8, 60, 112, 22, TFT_GREEN);
    tft_st7735_WriteString(12, 66, "VERDE", Font_7x10, TFT_BLACK, TFT_GREEN);
    tft_st7735_FillRectangle(8, 86, 112, 22, TFT_BLUE);
    tft_st7735_WriteString(12, 92, "AZUL", Font_7x10, TFT_WHITE, TFT_BLUE);

    HAL_Delay(HMI_SPLASH_MS);
}

/* ------------------------------------------------------------------------- */
/* ---- page_ambient (pagina 1/3) ----
 * Temperatura de control en grande, de que sensor viene, humedad, presion, consigna y ventilador
 * (la letra final es A de automatico o M de manual). Color de la temperatura: verde por debajo de la
 * consigna, amarillo desde la consigna y rojo desde consigna + CTRL_BAND_C; tambien rojo si no hay
 * temperatura valida. Los datos no validos se muestran como "--". */
static void page_ambient(const SharedData_t *d)
{
    char t[12], h[12], p[12], sp[12];
    bool ok = (d->control_source != CTRL_SRC_NONE);
    uint16_t tc = C_OK;

    if (!ok)                                         tc = C_BAD;
    else if (d->control_temp >= (d->setpoint + CTRL_BAND_C)) tc = C_BAD;
    else if (d->control_temp >= d->setpoint)         tc = C_WARN;

    Fmt_Fixed(t,  sizeof t,  d->control_temp, ok, 1, "--.-");
    Fmt_Fixed(h,  sizeof h,  d->humidity,     (d->valid_mask & SENS_HTU21)  != 0U, 1, "--");
    Fmt_Fixed(p,  sizeof p,  d->pressure,     (d->valid_mask & SENS_BMP180) != 0U, 1, "--");
    Fmt_Fixed(sp, sizeof sp, d->setpoint,     true, 1, "--");

    putf(S_L0, 2, 15, 18, Font_7x10,  C_DIM,  C_BG, "Temp. de control");
    putf(S_L1, 0, 27,  8, Font_16x26, tc,     C_BG, "%s C", t);
    putf(S_L2, 2, 56, 18, Font_7x10,  C_DIM,  C_BG, "Fuente: %s", ok ? Ctrl_SourceName(d->control_source) : "ninguna");
    putf(S_L3, 2, 69, 18, Font_7x10,  C_TEXT, C_BG, "Hum   %s %%", h);
    putf(S_L4, 2, 81, 18, Font_7x10,  C_TEXT, C_BG, "Pres  %s hPa", p);
    putf(S_L5, 2, 94, 18, Font_7x10,  (s_mode == HMI_EDIT) ? C_WARN : C_INFO, C_BG, "Consigna %s C", sp);
    putf(S_L6, 2, 105, 18, Font_7x10, C_TEXT, C_BG, "Ventilador %d %% %c", (int)(d->fan_duty + 0.5f), Bringup_FanIsAuto() ? 'A' : 'M');
}

/* ---- page_light (pagina 2/3) ----
 * Luz en lux, ruido en dB y temperatura del liquido (DS18B20). */
static void page_light(const SharedData_t *d)
{
    char l[12], n[12], q[12];
    Fmt_Fixed(q, sizeof q, d->temp_ds18b20, (d->valid_mask & SENS_DS18B20) != 0U, 1, "--.-");
    Fmt_Fixed(l, sizeof l, d->lux,      (d->valid_mask & SENS_BH1750) != 0U, 0, "--");
    Fmt_Fixed(n, sizeof n, d->noise_db, (d->valid_mask & SENS_MIC)    != 0U, 0, "--");

    putf(S_L0, 2, 15, 18, Font_7x10,  C_DIM,  C_BG, "Luz ambiente");
    putf(S_L1, 0, 27,  8, Font_16x26, C_WARN, C_BG, "%s lux", l);
    putf(S_L2, 2, 60, 18, Font_7x10,  C_DIM,  C_BG, "Ruido");
    putf(S_L3, 0, 72,  8, Font_16x26, C_INFO, C_BG, "%s dB", n);
    putf(S_L4, 2, 105, 18, Font_7x10, C_TEXT, C_BG, "Liquido %s C", q);
}

/* ---- page_status (pagina 3/3) ----
 * Estado del sistema: SD y RTC (OK o "--"), un indicador verde/rojo por sensor (DS, HTU, BMP, BH),
 * fecha, causa del ultimo reset, ultimo error y tiempo activo. */
static void page_status(const SharedData_t *d)
{
    putf(S_L0, 2, 15, 18, Font_7x10, C_TEXT, C_BG, "SD:%s  RTC:%s",
         ((d->degraded_mask & DEG_SD) != 0U) ? "--" : "OK", d->time_valid ? "OK" : "--");

    putf(S_L1, 2, 28, 18, Font_7x10, C_DIM, C_BG, "Sensores");
    put(S_F0,  2, 41, "DS ",  Font_7x10, ((d->valid_mask & SENS_DS18B20) != 0U) ? C_OK : C_BAD, C_BG);
    put(S_F1, 28, 41, "HTU ", Font_7x10, ((d->valid_mask & SENS_HTU21)   != 0U) ? C_OK : C_BAD, C_BG);
    put(S_F2, 63, 41, "BMP ", Font_7x10, ((d->valid_mask & SENS_BMP180)  != 0U) ? C_OK : C_BAD, C_BG);
    put(S_F3, 98, 41, "BH ",  Font_7x10, ((d->valid_mask & SENS_BH1750)  != 0U) ? C_OK : C_BAD, C_BG);

    if (d->time_valid) {
        putf(S_L2, 2, 56, 18, Font_7x10, C_TEXT, C_BG, "Fecha 20%02u-%02u-%02u",
             (unsigned)d->timestamp.year, (unsigned)d->timestamp.month, (unsigned)d->timestamp.day_of_month);
    } else {
        putf(S_L2, 2, 56, 18, Font_7x10, C_WARN, C_BG, "Fecha: sin hora");
    }
    putf(S_L3, 2, 69, 18, Font_7x10, C_TEXT, C_BG, "Reset: %s", d->reset_cause);
    putf(S_L4, 2, 82, 18, Font_7x10, C_TEXT, C_BG, "Err: %s",
         (d->last_error == 0U) ? "ninguno" : Error_Name((ErrorCode_t)d->last_error));
    putf(S_L5, 2, 95, 18, Font_7x10, C_DIM,  C_BG, "Activo: %lu s", (unsigned long)(HAL_GetTick() / 1000U));
}

/* ------------------------------------------------------------------------- */
/* Menu                                                                      */
/* ------------------------------------------------------------------------- */
/* Nombres de los seis campos de la pantalla de fecha y hora, con el mismo ancho para que queden alineados */
static const char *k_dt_name[6] = { "Anio ", "Mes  ", "Dia  ", "Hora ", "Min  ", "Seg  " };

/* ---- menu_item_text ----
 * Arma el texto de la opcion i del menu. Algunas dependen del estado actual: el ventilador muestra
 * Auto o su duty, el registro muestra ON o PAUSA y la SD alterna entre "Expulsar SD" y "Montar SD". */
static void menu_item_text(int i, char *out, size_t n)
{
    const SharedData_t *d = Data_Get();
    switch (i) {
    case M_FAN:
        if (Bringup_FanIsAuto()) snprintf(out, n, "Ventil: Auto");
        else                     snprintf(out, n, "Ventil: %d%%", (int)(d->fan_duty + 0.5f));
        break;
    case M_LOG:   snprintf(out, n, "Log SD: %s", Bringup_LogIsOn() ? "ON" : "PAUSA"); break;
    case M_SDEJ:  snprintf(out, n, "%s", Bringup_SdIsHeld() ? "Montar SD" : "Expulsar SD"); break;
    case M_TIME:  snprintf(out, n, "Fecha y hora"); break;
    case M_INFO:  snprintf(out, n, "Sistema"); break;
    case M_RESET: snprintf(out, n, "Reiniciar"); break;
    default:      snprintf(out, n, "Salir"); break;
    }
}

/* ---- page_menu ----
 * Dibuja las opciones del menu, una por linea, marcando la seleccionada con ">" y en amarillo. */
static void page_menu(void)
{
    char txt[20];
    for (int i = 0; i < M_COUNT; i++) {
        bool cur = (i == s_cur);
        menu_item_text(i, txt, sizeof txt);
        putf(S_L0 + i, 2, 16 + 13 * i, 18, Font_7x10, cur ? C_WARN : C_TEXT, C_BG, "%c%s", cur ? '>' : ' ', txt);
    }
}

/* ---- days_in_month ----
 * Dias del mes, con febrero de 29 en anios bisiestos. Un mes fuera de rango devuelve 31. */
static int days_in_month(int y, int m)
{
    static const uint8_t dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 31;
    int n = dm[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) n = 29;
    return n;
}

/* ---- dt_min / dt_max ----
 * Limites de cada campo de fecha y hora (0 anio, 1 mes, 2 dia, 3 hora, 4 minuto, 5 segundo). El
 * maximo del dia depende del mes y del anio elegidos. */
static int dt_min(int f) { return (f == 0) ? 2024 : ((f == 1 || f == 2) ? 1 : 0); }
static int dt_max(int f)
{
    switch (f) {
    case 0:  return 2099;
    case 1:  return 12;
    case 2:  return days_in_month(s_dt[0], s_dt[1]);
    case 3:  return 23;
    default: return 59;
    }
}

/* ---- dt_load ----
 * Carga en la pantalla de edicion la hora actual del sistema. Si el RTC no es confiable, empieza
 * desde 2026-01-01 00:00:00. Deja el cursor en el anio. */
static void dt_load(void)
{
    const SharedData_t *d = Data_Get();
    if (d->time_valid) {
        s_dt[0] = 2000 + (int)d->timestamp.year;
        s_dt[1] = (int)d->timestamp.month;
        s_dt[2] = (int)d->timestamp.day_of_month;
        s_dt[3] = (int)d->timestamp.hours;
        s_dt[4] = (int)d->timestamp.minutes;
        s_dt[5] = (int)d->timestamp.seconds;
    } else {
        s_dt[0] = 2026; s_dt[1] = 1; s_dt[2] = 1; s_dt[3] = 0; s_dt[4] = 0; s_dt[5] = 0;
    }
    s_dt_f = 0;
}

/* ---- dow_of ----
 * Dia de la semana de una fecha para el DS3231 (1 = lunes ... 7 = domingo), por el metodo de tabla
 * de Sakamoto. Es la misma cuenta que day_of_week de task_bt.c. */
static uint8_t dow_of(int y, int m, int d)     /* 1 = lunes .. 7 = domingo */
{
    static const uint8_t t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y -= 1;
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;     /* 0 = domingo */
    return (uint8_t)((w == 0) ? 7 : w);
}

/* ---- dt_apply ----
 * Aplica la fecha y hora editadas: corrige el dia si excede el mes, arma la estructura del DS3231 y
 * la escribe con Acq_RtcSet. Devuelve true si el RTC quedo confiable. */
static bool dt_apply(void)
{
    int dmax = days_in_month(s_dt[0], s_dt[1]);
    if (s_dt[2] > dmax) s_dt[2] = dmax;
    DS3231_Time t;
    t.seconds      = (uint8_t)s_dt[5];
    t.minutes      = (uint8_t)s_dt[4];
    t.hours        = (uint8_t)s_dt[3];
    t.day_of_week  = dow_of(s_dt[0], s_dt[1], s_dt[2]);
    t.day_of_month = (uint8_t)s_dt[2];
    t.month        = (uint8_t)s_dt[1];
    t.year         = (uint8_t)(s_dt[0] - 2000);
    bool ok = Acq_RtcSet(&t);
    printf("[HMI] hora ajustada %04d-%02d-%02d %02d:%02d:%02d (%s)\r\n",
           s_dt[0], s_dt[1], s_dt[2], s_dt[3], s_dt[4], s_dt[5], ok ? "ok" : "RTC no confiable");
    return ok;
}

/* ---- page_fan_edit ----
 * Pantalla de eleccion del ventilador: AUTO (segun temperatura) o un duty fijo de 0 a 100 % de a 5. */
static void page_fan_edit(void)
{
    char big[12];
    if (s_fan_idx == 0) snprintf(big, sizeof big, "AUTO");
    else                snprintf(big, sizeof big, "%d %%", (s_fan_idx - 1) * HMI_FAN_STEP);
    putf(S_L0, 2, 15, 18, Font_7x10,  C_DIM,  C_BG, "Ventilador");
    putf(S_L1, 0, 35,  8, Font_16x26, C_WARN, C_BG, "%s", big);
    putf(S_L2, 2, 75, 18, Font_7x10,  C_DIM,  C_BG, s_fan_idx == 0 ? "Segun temperatura" : "Fijo (manual)");
}

/* ---- page_dt_edit ----
 * Pantalla de fecha y hora: una linea por campo, el que se esta editando en amarillo con ">". */
static void page_dt_edit(void)
{
    putf(S_L0, 2, 15, 18, Font_7x10, C_DIM, C_BG, "Fecha y hora");
    for (int i = 0; i < 6; i++) {
        bool cur = (i == s_dt_f);
        putf(S_L1 + i, 2, 28 + 13 * i, 18, Font_7x10, cur ? C_WARN : C_TEXT, C_BG,
             "%c%s%0*d", cur ? '>' : ' ', k_dt_name[i], (i == 0) ? 4 : 2, s_dt[i]);
    }
}

/* ---- page_info ----
 * Pantalla "Sistema": causa del reset, tiempo activo, registros guardados en la SD, errores acumulados
 * (suma de los contadores de todas las causas), ciclos perdidos (200 ms y 1 s) y fecha de compilacion. */
static void page_info(const SharedData_t *d)
{
    uint32_t errs = 0U;
    for (int c = 1; c < (int)E_COUNT; c++) errs += Error_Count((ErrorCode_t)c);
    uint32_t up = HAL_GetTick() / 1000U;

    putf(S_L0, 2, 15, 18, Font_7x10, C_DIM,  C_BG, "Sistema");
    putf(S_L1, 2, 28, 18, Font_7x10, C_TEXT, C_BG, "Reset: %s", d->reset_cause);
    putf(S_L2, 2, 41, 18, Font_7x10, C_TEXT, C_BG, "Activo %luh%02lum", (unsigned long)(up / 3600U), (unsigned long)((up / 60U) % 60U));
    putf(S_L3, 2, 54, 18, Font_7x10, C_TEXT, C_BG, "Registros %lu", (unsigned long)Bringup_SdRecords());
    putf(S_L4, 2, 67, 18, Font_7x10, C_TEXT, C_BG, "Errores %lu", (unsigned long)errs);
    putf(S_L5, 2, 80, 18, Font_7x10, C_TEXT, C_BG, "Perd %lu/%lu", (unsigned long)Time_Overruns200ms(), (unsigned long)Time_Overruns1s());
    putf(S_L6, 2, 93, 18, Font_7x10, C_DIM,  C_BG, "%s", __DATE__);
}

/* ---- page_confirm ----
 * Pregunta si se reinicia la placa: clic = si, clic largo = no. */
static void page_confirm(void)
{
    putf(S_L1, 2, 35, 18, Font_7x10, C_WARN, C_BG, "Reiniciar la placa?");
    putf(S_L2, 2, 55, 18, Font_7x10, C_TEXT, C_BG, "Clic: SI");
    putf(S_L3, 2, 68, 18, Font_7x10, C_TEXT, C_BG, "Largo: NO");
}

/* ---- render ----
 * Dibuja la pantalla completa segun el modo. Si se pidio redibujado completo, borra y pinta el
 * encabezado; despues actualiza el encabezado (hora o tiempo activo, indicador de SD, pagina o
 * "EDITAR"/"MENU"), el cuerpo del modo actual y el pie con las instrucciones de las teclas. */
static void render(void)
{
    const SharedData_t *d = Data_Get();
    bool editing = (s_mode == HMI_EDIT) || (s_mode == HMI_FAN) || (s_mode == HMI_DT);
    uint16_t hbg = editing ? C_HDR_ED : C_HDR;

    if (s_need_full) {
        tft_st7735_FillScreen(C_BG);
        tft_st7735_FillRectangle(0, 0, 128, 13, hbg);
        invalidate_all();
        s_need_full = false;
    }

    /* Encabezado: hora y pagina (o EDIT) */
    if (d->time_valid) {
        putf(S_TIME, 2, 2, 8, Font_7x10, C_TEXT, hbg, "%02u:%02u:%02u",
             (unsigned)d->timestamp.hours, (unsigned)d->timestamp.minutes, (unsigned)d->timestamp.seconds);
    } else {
        putf(S_TIME, 2, 2, 8, Font_7x10, C_TEXT, hbg, "T+%lus", (unsigned long)(HAL_GetTick() / 1000U));
    }
    /* Estado de la SD en el encabezado de todas las paginas: verde = registrando, rojo = sin SD */
    putf(S_SDLED, 64, 2, 2, Font_7x10, ((d->degraded_mask & DEG_SD) != 0U) ? C_BAD : C_OK, hbg, "SD");
    if (editing)                  putf(S_PAGE, 84, 2, 6, Font_7x10, C_TEXT, hbg, "EDITAR");
    else if (s_mode == HMI_VIEW)  putf(S_PAGE, 84, 2, 6, Font_7x10, C_TEXT, hbg, "%d/%d", s_page + 1, HMI_PAGES);
    else                          putf(S_PAGE, 84, 2, 6, Font_7x10, C_TEXT, hbg, "MENU");

    switch (s_mode) {
    case HMI_MENU:    page_menu();           break;
    case HMI_FAN:     page_fan_edit();       break;
    case HMI_DT:      page_dt_edit();        break;
    case HMI_INFO:    page_info(d);          break;
    case HMI_CONFIRM: page_confirm();        break;
    default:
        switch (s_page) {
        case 0:  page_ambient(d); break;
        case 1:  page_light(d);   break;
        default: page_status(d);  break;
        }
        break;
    }

    switch (s_mode) {
    case HMI_EDIT: putf(S_FOOT, 2, 118, 18, Font_7x10, C_WARN, C_BG, "Giro +/-  Clic OK"); break;
    case HMI_FAN:  putf(S_FOOT, 2, 118, 18, Font_7x10, C_WARN, C_BG, "Giro +/-  Clic OK"); break;
    case HMI_DT:   putf(S_FOOT, 2, 118, 18, Font_7x10, C_WARN, C_BG, "Giro +/- Clic sig."); break;
    case HMI_MENU: putf(S_FOOT, 2, 118, 18, Font_7x10, C_DIM,  C_BG, "Clic:ok Largo:sale"); break;
    case HMI_INFO: putf(S_FOOT, 2, 118, 18, Font_7x10, C_DIM,  C_BG, "Clic: volver"); break;
    case HMI_CONFIRM: putf(S_FOOT, 2, 118, 18, Font_7x10, C_DIM, C_BG, ""); break;
    default:       putf(S_FOOT, 2, 118, 18, Font_7x10, C_DIM,  C_BG, "Clic:ed Largo:menu"); break;
    }
}

/* ------------------------------------------------------------------------- */
/* Entradas                                                                  */
/* ------------------------------------------------------------------------- */
/* ---- sw_down ----
 * true si el pulsador esta apretado (activo en bajo). */
static bool sw_down(void)
{
    return HAL_GPIO_ReadPin(ENC_SW_GPIO_Port, ENC_SW_Pin) == GPIO_PIN_RESET;
}

/* Auxiliares: clampi limita un valor a [lo, hi]; wrapi lo da la vuelta dentro de 0..n-1 (para el menu y las paginas) */
static int clampi(int v, int lo, int hi) { return (v < lo) ? lo : ((v > hi) ? hi : v); }
static int wrapi(int v, int n) { v %= n; return (v < 0) ? v + n : v; }

/* ---- on_rotate ----
 * Reacciona al giro del encoder segun el modo. "delta" es cuantos pasos se giro (con signo). En
 * edicion de fecha y hora, al pasarse del maximo se vuelve al minimo y al reves. */
static void on_rotate(int32_t delta)
{
    switch (s_mode) {
    case HMI_EDIT:
        (void)Ctrl_SetSetpoint(Data_Get()->setpoint + (float)delta);
        break;
    case HMI_MENU:
        s_cur = wrapi(s_cur + (int)delta, M_COUNT);
        break;
    case HMI_FAN:
        s_fan_idx = clampi(s_fan_idx + (int)delta, 0, FAN_IDX_MAX);
        break;
    case HMI_DT: {
        int lo = dt_min(s_dt_f), hi = dt_max(s_dt_f);
        int v = s_dt[s_dt_f] + (int)delta;
        if (v > hi) v = lo;                      /* da la vuelta */
        if (v < lo) v = hi;
        s_dt[s_dt_f] = v;
        break;
    }
    case HMI_VIEW: {
        int p = wrapi(s_page + (int)delta, HMI_PAGES);
        if (p != s_page) {
            s_page = p;
            s_need_full = true;
        }
        break;
    }
    default:
        break;
    }
}

/* Abre el menu */
static void enter_menu(void)
{
    s_mode = HMI_MENU;
    s_need_full = true;
}

/* ---- on_click ----
 * Reacciona al clic corto segun el modo; ver la tabla de la descripcion general. Casos a notar:
 *   - Desde la vista, entra a editar y salta a la pagina 1 para ver la consigna.
 *   - En el menu ejecuta la opcion elegida (ventilador, registro, SD, fecha, sistema, reinicio, salir).
 *   - En la confirmacion de reinicio espera 50 ms (para que salga el mensaje por consola) y reinicia. */
static void on_click(void)
{
    switch (s_mode) {
    case HMI_VIEW:                              /* entrar a editar la consigna */
        s_sp_backup = Data_Get()->setpoint;
        s_mode = HMI_EDIT;
        s_page = 0;
        break;
    case HMI_EDIT:                              /* confirmar */
        s_mode = HMI_VIEW;
        break;
    case HMI_MENU:
        switch (s_cur) {
        case M_FAN:
            s_fan_idx = Bringup_FanIsAuto() ? 0 : clampi((int)(Data_Get()->fan_duty / HMI_FAN_STEP + 0.5f) + 1, 1, FAN_IDX_MAX);
            s_mode = HMI_FAN;
            break;
        case M_LOG:  Bringup_LogSet(!Bringup_LogIsOn()); break;
        case M_SDEJ:
            if (Bringup_SdIsHeld()) Bringup_SdMount();
            else                    Bringup_SdEject();
            break;
        case M_TIME: dt_load(); s_mode = HMI_DT; break;
        case M_INFO: s_mode = HMI_INFO; break;
        case M_RESET: s_mode = HMI_CONFIRM; break;
        default:     s_mode = HMI_VIEW; break;
        }
        break;
    case HMI_FAN:                               /* aplicar */
        if (s_fan_idx == 0) {
            Bringup_FanAuto();
            printf("[HMI] ventilador: automatico\r\n");
        } else {
            float duty = (float)((s_fan_idx - 1) * HMI_FAN_STEP);
            if (!Bringup_FanManual(duty)) printf("[HMI] ventilador no disponible\r\n");
            else                          printf("[HMI] ventilador manual %d %%\r\n", (int)duty);
        }
        s_mode = HMI_MENU;
        break;
    case HMI_DT:                                /* siguiente campo; en el ultimo, aplicar */
        if (s_dt_f < 5) {
            s_dt_f++;
        } else {
            (void)dt_apply();
            s_mode = HMI_MENU;
        }
        break;
    case HMI_INFO:
        s_mode = HMI_MENU;
        break;
    case HMI_CONFIRM:
        printf("[HMI] reinicio solicitado desde el menu\r\n");
        HAL_Delay(50);
        NVIC_SystemReset();
        break;
    default:
        break;
    }
    s_need_full = true;
}

/* ---- on_long ----
 * Reacciona al clic largo segun el modo. Desde la vista abre el menu; en edicion de consigna cancela y
 * restaura el valor anterior; en el menu vuelve a la vista; en el resto vuelve al menu sin aplicar. */
static void on_long(void)
{
    switch (s_mode) {
    case HMI_VIEW:                              /* abrir el menu */
        s_cur = 0;
        enter_menu();
        return;
    case HMI_EDIT:                              /* cancelar y restaurar */
        (void)Ctrl_SetSetpoint(s_sp_backup);
        s_mode = HMI_VIEW;
        break;
    case HMI_MENU:
        s_mode = HMI_VIEW;
        break;
    default:                                    /* FAN, DT, INFO, CONFIRM: volver al menu sin aplicar */
        s_mode = HMI_MENU;
        break;
    }
    s_need_full = true;
}

/* ------------------------------------------------------------------------- */
/* Contador de interrupciones del encoder, solo para diagnostico */
static volatile uint32_t s_irq_count;   /* diagnostico: cuantas interrupciones del encoder llegaron */

/* ---- HMI_EncoderIRQ ----
 * La llama bsp_callbacks.c desde la interrupcion externa. Cuenta la interrupcion y, si el encoder ya
 * esta inicializado, se la pasa al driver. Corre en interrupcion: no debe hacer nada lento. */
void HMI_EncoderIRQ(uint16_t gpio_pin)
{
    s_irq_count++;
    if (s_enc_ready) KY040_IRQ_Handler(&s_enc, gpio_pin);
}

/* ---- HMI_Init ----
 * Inicializa la pantalla, muestra la prueba de colores (bloquea unos segundos) e inicializa el
 * encoder con un rango de posicion amplio. Deja la interfaz en la vista normal, pagina 1. */
void HMI_Init(void)
{
    tft_st7735_Init(&hspi5, HMI_TFT_ROTATION);
    printf("[TFT] prueba: deben verse bordes blancos completos y barras ROJO, VERDE y AZUL\r\n");
    splash();

    KY040_Init(&s_enc, ENC_CLK_GPIO_Port, ENC_CLK_Pin, ENC_DT_GPIO_Port, ENC_DT_Pin,
               ENC_SW_GPIO_Port, ENC_SW_Pin, -100000, 100000);
    s_last_pos = KY040_GetPosition(&s_enc);
    s_enc_ready = true;

    s_mode = HMI_VIEW;
    s_page = 0;
    s_need_full = true;
    s_press_active = false;
    s_wait_release = false;
    s_last_act = HAL_GetTick();
    s_ready = true;
    printf("[HMI] pantalla y encoder listos\r\n");
}

/* ---- HMI_Poll ----
 * Se llama en cada vuelta del lazo principal. En orden:
 *   1. Diagnostico opcional del encoder por consola.
 *   2. Pulsador: distingue clic corto (se suelta tras al menos HMI_CLICK_MIN_MS) de largo (sigue
 *      apretado HMI_LONG_PRESS_MS) y llama a on_click u on_long.
 *   3. Giro: calcula cuanto cambio la posicion y llama a on_rotate.
 *   4. Inactividad: cancela la edicion o cierra el menu.
 *   5. Redibuja si hubo alguna accion o si vencieron los 200 ms. */
void HMI_Poll(void)
{
    bool dirty = false;

    if (!s_ready) return;

#if HMI_DEBUG_ENC
    {   /* diagnostico por consola: llegan las interrupciones? */
        static uint32_t last_n;
        uint32_t n = s_irq_count;
        if ((n != last_n) && Tick_Elapsed(s_dbg_t, 300U)) {
            s_dbg_t = HAL_GetTick();
            printf("[ENC] irq=%lu pos=%ld sw=%d\r\n", (unsigned long)n,
                   (long)KY040_GetPosition(&s_enc), (int)sw_down());
            last_n = n;
        }
    }
#endif

    /* Pulsador: corto al soltar, largo a los HMI_LONG_PRESS_MS sin soltar */
    if (KY040_IsButtonPressed(&s_enc) && !s_wait_release) {
        s_press_active = true;
        s_press_t0 = HAL_GetTick();
    }
    if (s_press_active) {
        bool down = sw_down();
        if (down && Tick_Elapsed(s_press_t0, HMI_LONG_PRESS_MS)) {
            s_press_active = false;
            s_wait_release = true;            /* ignora el pulsador hasta que lo suelten */
            on_long();
            dirty = true;
            s_last_act = HAL_GetTick();
        } else if (!down && Tick_Elapsed(s_press_t0, HMI_CLICK_MIN_MS)) {
            s_press_active = false;
            on_click();
            dirty = true;
            s_last_act = HAL_GetTick();
        }
    }
    if (s_wait_release && !sw_down()) s_wait_release = false;

    /* Giro: se cuenta la diferencia contra la ultima posicion leida */
    int32_t pos = KY040_GetPosition(&s_enc);
    int32_t delta = pos - s_last_pos;
    s_last_pos = pos;
    if (delta != 0) {
#if HMI_ENC_INVERT
        delta = -delta;
#endif
        on_rotate(delta);
        dirty = true;
        s_last_act = HAL_GetTick();
    }

    /* Edicion abandonada: se cancela */
    if ((s_mode == HMI_EDIT) && Tick_Elapsed(s_last_act, HMI_EDIT_TIMEOUT_MS)) {
        on_long();
        dirty = true;
    } else if ((s_mode != HMI_VIEW) && (s_mode != HMI_EDIT) && Tick_Elapsed(s_last_act, HMI_MENU_TIMEOUT_MS)) {
        s_mode = HMI_VIEW;                      /* menu abandonado: vuelve a la vista */
        s_need_full = true;
        dirty = true;
    }

    /* Redibuja si el usuario hizo algo o si toca el refresco periodico de 200 ms */
    if (dirty || Time_Take200ms()) render();
}
