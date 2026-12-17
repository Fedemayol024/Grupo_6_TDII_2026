/**
 * @file fmt_util.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz de la utilidad de formato de números con decimales sin usar %f.
 * @details Declara Fmt_Fixed(), que convierte un float a texto con una cantidad fija de decimales sin
 *          depender del soporte de printf con punto flotante, que newlib-nano no incluye por defecto.
 *          La usan el registro CSV, la consola y la pantalla para mostrar las medidas.
 * @version 1.0
 * @date 2026
 */
#ifndef FMT_UTIL_H
#define FMT_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Escribe un número con decimales fijos, o un texto alternativo si el dato no es válido.
 * @details Redondea al más cercano (el 5 se redondea hacia afuera del cero). Pensada para que el campo de
 *          un dato inválido salga vacío en el CSV ("") o como "--" en la consola, sin mostrar un número
 *          engañoso.
 * @param[out] buf         Buffer donde se escribe el texto.
 * @param[in]  len         Tamaño de buf en bytes. Si el texto no entra, se trunca.
 * @param[in]  v           Valor a escribir.
 * @param[in]  valid       true si v es un dato válido; false para escribir invalid_txt.
 * @param[in]  dec         Cantidad de decimales: 0, 1 o 2. Un valor mayor se trata como 2.
 * @param[in]  invalid_txt Texto a escribir si valid es false (por ejemplo "" o "--"). No debe ser NULL.
 * @note v no debe ser NaN ni superar unos 21 millones (con 2 decimales) o unos 2000 millones (con 0 decimales):
 *       fuera de ese rango la conversión a entero no está definida. Para los datos del proyecto sobra
 *       margen.
 */
void Fmt_Fixed(char *buf, size_t len, float v, bool valid, uint8_t dec, const char *invalid_txt);

#endif /* FMT_UTIL_H */
