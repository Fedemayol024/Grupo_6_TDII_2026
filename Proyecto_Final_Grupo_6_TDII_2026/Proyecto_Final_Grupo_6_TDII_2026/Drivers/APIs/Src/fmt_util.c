/**
 * @file fmt_util.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación del formato de números con decimales fijos sin usar %f.
 * @details Convierte el float a un entero escalado (multiplicado por 10 o 100), lo redondea y arma el
 *          texto con la parte entera y la parte decimal por separado, usando solo enteros en printf.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Por que existe
 *  --------------
 *  La biblioteca de C que usa CubeIDE por defecto (newlib-nano) no incluye el soporte de printf para
 *  float: un "%f" imprime vacio. Activarlo suma varios kilobytes de codigo. En lugar de eso, este
 *  modulo escribe el numero usando solo enteros.
 *
 *  Como funciona (ejemplo: 25.46 con 1 decimal)
 *  --------------------------------------------
 *    1. Se multiplica por 10 (la escala depende de los decimales): 254,6.
 *    2. Se suma 0,5 para redondear y se trunca a entero: 255.
 *    3. Parte entera = 255 / 10 = 25.  Parte decimal = 255 % 10 = 5.   Resultado: "25.5".
 *  Para valores negativos se trabaja con el valor absoluto y se antepone el signo "-" al final.
 *
 *  Comportamiento comprobado (compilado y probado en PC)
 *  -----------------------------------------------------
 *      valor     0 dec   1 dec   2 dec
 *      25.46     25      25.5    25.46
 *      -3.5      -4      -3.5    -3.50
 *      -0.04     0       0.0     -0.04      (nunca se escribe "-0.0")
 *      99.995    100     100.0   100.00
 *      1013.25   1013    1013.3  1013.25
 *
 *  Limites a tener en cuenta
 *  -------------------------
 *    - Los decimales solo pueden ser 0, 1 o 2; cualquier valor mayor se trata como 2.
 *    - Si el texto no entra en el buffer, snprintf lo corta sin avisar (por eso los llamadores usan
 *      buffers de 12 bytes, de sobra para los rangos del proyecto).
 *    - Un NaN o un valor enorme hace que la conversion a entero no este definida; el proyecto filtra
 *      los datos invalidos con "valid" antes de llegar aca.
 * ============================================================================
 */

#include "fmt_util.h"
#include <stdio.h>

/*
 * Escribe v en buf con "dec" decimales, o invalid_txt si valid es false.
 * Todos los calculos usan enteros de 32 bits con signo; "x" es el valor ya multiplicado por la
 * escala (10 o 100) y redondeado.
 */
/* ------------------------------------------------------------------------- */
void Fmt_Fixed(char *buf, size_t len, float v, bool valid, uint8_t dec, const char *invalid_txt)
{
    /* Dato invalido: se escribe el texto alternativo (vacio en el CSV, "--" en la consola) */
    if (!valid) {
        snprintf(buf, len, "%s", invalid_txt);
        return;
    }

    /* Escala segun los decimales pedidos: 0 -> 1, 1 -> 10, 2 (o mas) -> 100 */
    int32_t scale = (dec == 0U) ? 1 : ((dec == 1U) ? 10 : 100);

    /* Redondeo al mas cercano: se suma 0,5 si es positivo o se resta si es negativo, y el cast a
     * entero trunca hacia cero. Asi el 5 siempre se redondea hacia afuera del cero. */
    int32_t x = (int32_t)(v * (float)scale + ((v >= 0.0f) ? 0.5f : -0.5f));

    /* Se separa el signo para trabajar con un valor positivo. Si el redondeo dio 0 (por ejemplo
     * -0.04 con 1 decimal), x no es negativo y no se escribe el signo. */
    const char *sign = "";
    if (x < 0) { x = -x; sign = "-"; }

    /* x / scale es la parte entera y x % scale la parte decimal. %01ld y %02ld rellenan con ceros
     * a la izquierda para conservar los ceros decimales (por ejemplo 25.05). Se castea a long
     * porque %ld espera long y int32_t puede ser int o long segun el compilador. */
    if (dec == 0U)      snprintf(buf, len, "%s%ld", sign, (long)x);
    else if (dec == 1U) snprintf(buf, len, "%s%ld.%01ld", sign, (long)(x / scale), (long)(x % scale));
    else                snprintf(buf, len, "%s%ld.%02ld", sign, (long)(x / scale), (long)(x % scale));
}
