/**
 * @file retarget_io.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Redirección de printf() hacia el driver UART no bloqueante (USART3, puerto virtual del ST-LINK).
 * @details Define __io_putchar(), la función a la que llega cada carácter que imprime printf(). De esta
 *          forma los mensajes del programa aparecen en la consola serie de la PC sin bloquear el lazo
 *          principal.
 * @note syscalls.c, generado por CubeIDE, ya define _write() y esa función llama a __io_putchar() una vez
 *       por carácter. Por eso aquí solo se define __io_putchar() y no se redefine _write().
 *       Si el buffer de transmisión del driver está lleno, el carácter se descarta (ver
 *       UART_Driver_GetTxOverflowCount()).
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Cadena completa de una llamada a printf("hola")
 *  -----------------------------------------------
 *
 *      printf()            (libreria C)
 *        -> _write()       (syscalls.c, generado por CubeIDE: recibe el texto completo)
 *          -> __io_putchar()   (este archivo: recibe UN caracter por vez)
 *            -> UART_Driver_SendChar()   (driver UART: lo deja en un buffer circular)
 *              -> la interrupcion de transmision lo envia por USART3 al ST-LINK -> PC
 *
 *  Por que es "no bloqueante"
 *  --------------------------
 *  UART_Driver_SendChar() no espera a que el caracter salga por el cable: solo lo guarda en un
 *  buffer y vuelve enseguida. Asi un printf() largo no frena el lazo principal ni deja pasar el
 *  tiempo de los presupuestos de la MEF ni del watchdog.
 *
 *  Costo de esa decision
 *  ---------------------
 *  Si se imprime mas rapido de lo que la UART puede enviar, el buffer se llena y los caracteres
 *  sobrantes se pierden (el mensaje aparece cortado en la consola). La cantidad de caracteres
 *  perdidos se puede consultar con UART_Driver_GetTxOverflowCount().
 *
 *  Por que solo se define __io_putchar
 *  -----------------------------------
 *  El syscalls.c de CubeIDE ya trae _write(). Si aqui se definiera otra, el enlazador daria error
 *  de definicion multiple. Basta con proveer __io_putchar, que _write() ya espera.
 * ============================================================================
 */

#include "main.h"
#include <uart_STM32.h>

/* Recibe un caracter desde _write(), lo manda al buffer de transmision del driver y devuelve el mismo
 * caracter. No avisa si el buffer estaba lleno: en ese caso el caracter se pierde sin ningun error. */
int __io_putchar(int ch)
{
    UART_Driver_SendChar((char)ch);
    return ch;
}
