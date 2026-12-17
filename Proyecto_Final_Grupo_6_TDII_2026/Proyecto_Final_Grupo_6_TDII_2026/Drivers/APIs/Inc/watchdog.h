/**
 * @file watchdog.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Interfaz del perro guardián independiente (IWDG), configurado por registros.
 * @details No depende de que el módulo esté habilitado en CubeMX.
 *
 *          El IWDG usa el oscilador LSI (nominal 32 kHz, pero de 17 a 47 kHz según la unidad). Con
 *          prescaler /64 el timeout real queda entre ~0,5x y ~1,9x el nominal. Por eso el timeout nominal
 *          se elige con margen sobre el peor caso medido del ciclo (la inicialización de la SD puede
 *          bloquear ~1,3 s).
 * @note Una vez iniciado, el IWDG no se puede detener por software.
 * @version 1.0
 * @date 2026
 */
#ifndef WATCHDOG_H
#define WATCHDOG_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Timeout nominal del watchdog, en ms (máximo ~8000).
 * @details Se puede redefinir antes de incluir este archivo.
 */
#ifndef WDG_TIMEOUT_MS
#define WDG_TIMEOUT_MS 3000U
#endif

/**
 * @brief Arranca el IWDG con el timeout indicado.
 * @details Una vez iniciado no se puede detener. Con el depurador detenido el IWDG se congela, para que
 *          no reinicie la placa mientras se depura.
 * @param timeout_ms Timeout nominal, en ms (se limita al rango que admite el contador).
 * @return true si el IWDG quedó configurado; false si no se actualizaron a tiempo sus registros.
 */
bool Wdg_Start(uint32_t timeout_ms);

/**
 * @brief Refresca el contador del watchdog.
 * @note No hace nada hasta que Wdg_Start() haya arrancado el IWDG.
 */
void Wdg_Refresh(void);

/**
 * @brief Indica si el watchdog ya fue iniciado.
 * @return true si Wdg_Start() ya arrancó el IWDG.
 */
bool Wdg_IsActive(void);

#endif /* WATCHDOG_H */
