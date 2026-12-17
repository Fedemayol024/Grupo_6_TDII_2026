/**
 * @file bringup.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de la capa de integración: inicialización del hardware, servicios por vuelta y etapas por segundo.
 * @details Declara las funciones que enlazan la máquina de estados (task_mef.c) con los módulos del sistema:
 *          la inicialización de periféricos, el servicio que corre en cada vuelta del lazo principal y las
 *          cuatro etapas del ciclo de 1 s (ADQUISICIÓN, CONTROL, REGISTRO y COMUNICACIÓN). También expone el
 *          mando del ventilador y el control de la tarjeta SD para el Bluetooth y el menú de la pantalla.
 * @version 1.0
 * @date 2026
 */
#ifndef BRINGUP_H
#define BRINGUP_H

#include <stdbool.h>
#include <stdint.h>

/* ------------------------------------------------------------------------- */
/*  Interfaz con main.c                                                      */
/* ------------------------------------------------------------------------- */

/**
 * @brief Prepara la máquina de estados.
 * @details Se llama una sola vez desde main(), antes del while (1). Solo inicializa la MEF (MEF_Init());
 *          el hardware se configura después, en el estado INIT, mediante Bringup_HwInit().
 */
void Bringup_Init(void);

/**
 * @brief Ejecuta una vuelta del lazo principal.
 * @details Se llama en cada iteración del while (1) de main(). Equivale a MEF_Update(): refresca el
 *          watchdog, atiende los servicios y ejecuta la acción del estado actual.
 */
void Bringup_Run(void);

/* ------------------------------------------------------------------------- */
/*  Funciones usadas por la MEF (task_mef.c)                                 */
/* ------------------------------------------------------------------------- */

/**
 * @brief Inicializa todo el hardware y los módulos (estado INIT).
 * @details Orden: consola, ventilador (queda al 100 %), base de tiempos, datos compartidos, causa del
 *          reset, sensores y RTC, tarjeta SD, micrófono, Bluetooth y, por último, pantalla y encoder.
 *          Las fallas no se resuelven aquí: se registran con Error_Report() y la MEF decide qué hacer.
 * @note Bloquea unos 3 s por la prueba de colores de la pantalla.
 */
void Bringup_HwInit(void);

/**
 * @brief Atiende los servicios que deben correr en cada vuelta del lazo.
 * @details Procesa la consola (UART), avanza las máquinas de estado de los sensores, la pantalla y el
 *          encoder, el micrófono y el Bluetooth, y lee las teclas de la consola. Termina actualizando
 *          la base de tiempos.
 * @note No debe bloquear: se ejecuta incluso mientras la MEF espera en IDLE.
 */
void Bringup_Service(void);

/**
 * @brief Etapa ADQUISICIÓN del ciclo de 1 s.
 * @details Invierte el LED de latido LD1, verifica el PWM del ventilador (una falla es crítica) y lee los
 *          sensores y el RTC con Task_Acquire().
 */
void Bringup_StepAcq(void);

/**
 * @brief Etapa CONTROL del ciclo de 1 s.
 * @details Calcula el duty del ventilador con Task_Control(), pero solo en modo automático. En modo
 *          manual no modifica el duty.
 */
void Bringup_StepControl(void);

/**
 * @brief Etapa REGISTRO del ciclo de 1 s.
 * @details Arma la línea CSV y la escribe en la tarjeta SD. Si la SD no está montada y corresponde,
 *          reintenta el montaje. Si una escritura falla, desmonta la tarjeta e informa E_SD_WRITE.
 *          También actualiza el bit de modo degradado de la SD.
 */
void Bringup_StepLog(void);

/**
 * @brief Etapa COMUNICACIÓN del ciclo de 1 s.
 * @details Imprime por la consola el resumen del ciclo y envía por Bluetooth la misma línea CSV que
 *          se guardó en la SD.
 */
void Bringup_StepComm(void);

/**
 * @brief Lleva el ventilador al estado seguro (100 %).
 * @details La usa la MEF antes de un reinicio ordenado. No hace nada si el ventilador no está habilitado
 *          en la compilación.
 */
void Bringup_FanSafe(void);

/**
 * @brief Deja salir la consola y espera antes de un reinicio.
 * @details Bloquea durante el tiempo indicado, vaciando la cola de transmisión de la UART y refrescando
 *          el watchdog. Se usa justo antes de NVIC_SystemReset() para que el último mensaje alcance a
 *          enviarse.
 * @param ms Tiempo de espera en milisegundos.
 */
void Bringup_Flush(uint32_t ms);

/* ------------------------------------------------------------------------- */
/*  Mando del ventilador para otros módulos (Bluetooth, menú)                */
/* ------------------------------------------------------------------------- */

/**
 * @brief Indica si el ventilador está en modo automático.
 * @return true si el duty lo calcula el control por temperatura; false si está en modo manual.
 */
bool Bringup_FanIsAuto(void);

/**
 * @brief Vuelve al control automático del ventilador.
 */
void Bringup_FanAuto(void);

/**
 * @brief Pasa el ventilador a modo manual con un duty fijo.
 * @param duty_percent Porcentaje de ventilador encendido, de 0 a 100.
 * @return true si se aplicó el duty; false si el ventilador no está disponible o el valor es inválido.
 */
bool Bringup_FanManual(float duty_percent);

/* ------------------------------------------------------------------------- */
/*  Tarjeta SD (menú de la pantalla)                                         */
/* ------------------------------------------------------------------------- */

/**
 * @brief Indica si la tarjeta SD está montada y con el archivo abierto.
 * @return true si se puede registrar; false si no está montada.
 */
bool Bringup_SdIsOk(void);

/**
 * @brief Indica si la tarjeta fue expulsada por el usuario.
 * @return true si está expulsada y no se reintenta el montaje hasta pedirlo con Bringup_SdMount().
 */
bool Bringup_SdIsHeld(void);

/**
 * @brief Indica si el registro está activo.
 * @return true si se escriben registros; false si está en pausa (la tarjeta puede seguir montada).
 */
bool Bringup_LogIsOn(void);

/**
 * @brief Pausa o reanuda el registro sin desmontar la tarjeta.
 * @param on true para reanudar; false para pausar.
 */
void Bringup_LogSet(bool on);

/**
 * @brief Cierra el archivo y desmonta la tarjeta.
 * @details Graba lo pendiente, cierra DATOS.CSV, desmonta el volumen y evita nuevos reintentos de
 *          montaje. Después de esta llamada se puede retirar la tarjeta sin perder datos.
 */
void Bringup_SdEject(void);

/**
 * @brief Pide volver a montar la tarjeta.
 * @details No monta en el momento: deja el reintento vencido para que lo haga Bringup_StepLog() en el
 *          próximo ciclo, dentro del presupuesto de la etapa REGISTRO.
 */
void Bringup_SdMount(void);

/**
 * @brief Devuelve la cantidad de registros escritos desde el arranque.
 * @return Cantidad de líneas de datos escritas en la SD; no se reinicia al remontar la tarjeta.
 */
uint32_t Bringup_SdRecords(void);

#endif /* BRINGUP_H */
