/**
 * @file task_hmi.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de usuario: pantalla TFT ST7735 (SPI5) y encoder KY-040 con pulsador.
 * @details Navegación con un solo encoder:
 *  - En la vista normal:
 *      - girar: cambia de página (Ambiente, Luz y ruido, Estado);
 *      - clic corto: entra a editar la consigna;
 *      - clic largo (0,8 s): abre el menú.
 *  - Editando la consigna: girar cambia la consigna en pasos de ±1 °C, clic corto confirma, clic largo
 *    cancela y restaura el valor anterior, y 30 s sin tocar también cancelan.
 *  - En el menú: girar elige la opción y clic corto la ejecuta (ventilador, registro en la SD, expulsar o
 *    montar la SD, fecha y hora, información del sistema, reiniciar, salir). Clic largo vuelve a la vista, y
 *    60 s sin tocar también.
 *
 *  La pantalla se refresca cada 200 ms y solo se redibujan los campos que cambiaron.
 * @note La descripción original de este encabezado cubría solo las páginas y la edición de la consigna; el
 *       menú se agregó después y está descrito aquí.
 * @version 1.0
 * @date 2026
 */
#ifndef TASK_HMI_H
#define TASK_HMI_H

#include "main.h"
#include <stdint.h>

/**
 * @brief Inicializa la pantalla TFT y el encoder.
 * @details Muestra una prueba de colores y bordes para verificar la pantalla y deja la interfaz en la
 *          vista normal.
 * @note Bloquea unos segundos (HMI_SPLASH_MS), por lo que solo debe llamarse durante el arranque.
 */
void HMI_Init(void);

/**
 * @brief Atiende el encoder y refresca la pantalla.
 * @note Llamar en cada vuelta del super-loop. No hace nada hasta que HMI_Init() terminó.
 */
void HMI_Poll(void);

/**
 * @brief Entrada de las interrupciones externas del encoder.
 * @param gpio_pin Pin que disparó la interrupción.
 * @note Llamar desde HAL_GPIO_EXTI_Callback() (en bsp_callbacks.c). Es segura antes de HMI_Init(): hasta
 *       que el encoder está inicializado ignora las interrupciones.
 */
void HMI_EncoderIRQ(uint16_t gpio_pin);

#endif /* TASK_HMI_H */
