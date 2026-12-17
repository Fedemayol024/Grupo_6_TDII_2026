/**
 * @file cooler_mosfet_STM32.h
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Cabecera del driver de un cooler de 2 hilos (12 V) controlado por PWM a través de un MOSFET (STM32 HAL).
 * @details Define los códigos de estado, la estructura de la instancia y los prototipos para controlar la
 *          velocidad del ventilador con un canal de timer, con arranque asistido, duty mínimo, estado seguro
 *          y autocontrol del PWM.
 *
 *          Uso típico:
 *          1. En CubeMX, un canal de timer en "PWM Generation" modo PWM 1 (p. ej. TIM4 CH4).
 *             La frecuencia la fijan PSC y ARR (ej.: timer a 90 MHz, PSC = 0, ARR = 3599 -> 25 kHz).
 *          2. Cooler_Init() arranca el PWM directamente en 100 % (estado seguro).
 *          3. Cooler_SetDuty() desde la tarea de control y Cooler_Process() en cada vuelta del bucle.
 *          4. Cooler_SelfCheck() una vez por ciclo para detectar un timer detenido o registros corruptos.
 *
 *          Polaridad: el parámetro hw_inverts indica si el circuito externo invierte la señal (etapa con
 *          transistor NPN: pin alto = ventilador apagado). El driver lee la polaridad real del canal
 *          (bit CCxP de CCER), de modo que funciona con CH Polarity = High o Low en CubeMX y el duty
 *          que se pide es siempre el porcentaje de ventilador ENCENDIDO.
 *
 *          Ventiladores de 2 hilos: llevan electrónica propia y con PWM sobre la alimentación suelen
 *          (a) detenerse por debajo de cierto duty (Cooler_SetMinDuty) y (b) no arrancar solos con duty
 *          intermedio. Para (b) existe el arranque asistido (Cooler_SetKickStart): al pasar de apagado a
 *          encendido se aplica 100 % durante un tiempo y luego el duty pedido.
 *
 *          Falla segura: un valor inválido (NaN) lleva al ventilador al 100 %, nunca a 0.
 *
 * @note El canal debe estar en PWM modo 1 (el default de CubeMX); Cooler_Init() lo verifica.
 * @warning No es reentrante: usar siempre desde el mismo contexto (bucle principal).
 * @version 1.0
 * @date 2026
 */

#ifndef COOLER_MOSFET_STM32_H
#define COOLER_MOSFET_STM32_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include <stdbool.h>
#include <stdint.h>

/** @brief Códigos de estado del driver. */
typedef enum {
    COOLER_OK = 0,          /**< Operación exitosa */
    COOLER_ERR_PARAM,       /**< Parámetro inválido, ARR inválido o canal que no está en PWM modo 1 */
    COOLER_ERR_NOT_INIT,    /**< Driver sin inicializar */
    COOLER_ERR_HAL,         /**< La HAL no pudo arrancar el PWM */
    COOLER_ERR_TIMER        /**< Autocontrol: timer o canal detenidos, o registro de comparación alterado */
} Cooler_Status_t;

/**
 * @brief Instancia del ventilador.
 * @details Guarda la configuración y el estado de un ventilador. Se inicializa con Cooler_Init(); los
 *          campos no deben modificarse directamente desde fuera del driver.
 */
typedef struct {
    TIM_HandleTypeDef *htim;       /**< Timer del PWM */
    uint32_t           channel;    /**< TIM_CHANNEL_1 a TIM_CHANNEL_4 */
    bool               hw_inverts; /**< true si la etapa externa invierte la señal */
    float              min_duty;   /**< % mínimo cuando está encendido (0 = sin límite) */
    float              duty;       /**< % realmente aplicado en este momento */
    float              target;     /**< % pedido por el control (después de limitar) */
    uint32_t           kick_ms;    /**< Duración del arranque asistido (0 = desactivado) */
    uint32_t           kick_start; /**< Marca de tiempo (ms) del inicio del arranque asistido */
    bool               kicking;    /**< true mientras dura el arranque asistido */
    bool               initialized;/**< true una vez que Cooler_Init() terminó bien */
} Cooler_t;

/**
 * @brief Verifica el canal, arranca el PWM y aplica 100 % (estado seguro).
 * @details Comprueba que el canal sea válido, que ARR no sea 0 ni 0xFFFFFFFF y que el canal esté en PWM
 *          modo 1. Deja el duty mínimo en 0 y el arranque asistido desactivado.
 * @param[out] dev        Instancia a inicializar.
 * @param[in]  htim       Handle del timer ya inicializado (MX_TIMx_Init()).
 * @param[in]  channel    Canal PWM (TIM_CHANNEL_x).
 * @param[in]  hw_inverts true si el circuito externo invierte la señal (etapa NPN).
 * @return COOLER_OK, COOLER_ERR_PARAM o COOLER_ERR_HAL.
 */
Cooler_Status_t Cooler_Init(Cooler_t *dev, TIM_HandleTypeDef *htim, uint32_t channel, bool hw_inverts);

/**
 * @brief Pide un duty de ventilador encendido, en porcentaje.
 * @details Se limita a 0-100 %. Un valor mayor que 0 y menor que min_duty se sube a min_duty (evita que
 *          el cooler se detenga). 0 apaga el ventilador. Si el arranque asistido está activo y el
 *          ventilador estaba apagado, se aplica 100 % durante kick_ms y luego el duty pedido (requiere
 *          llamar a Cooler_Process()). NaN aplica el estado seguro (100 %) y devuelve COOLER_ERR_PARAM.
 * @param[in,out] dev     Instancia del ventilador.
 * @param[in]     percent Porcentaje de ventilador encendido (0 a 100).
 * @return COOLER_OK, COOLER_ERR_NOT_INIT (driver sin inicializar) o COOLER_ERR_PARAM (valor NaN).
 */
Cooler_Status_t Cooler_SetDuty(Cooler_t *dev, float percent);

/**
 * @brief Estado seguro: 100 % ignorando min_duty.
 * @details Cancela el arranque asistido y reinicia el PWM si estaba detenido.
 * @param[in,out] dev Instancia del ventilador.
 * @return COOLER_OK, COOLER_ERR_NOT_INIT (dev o su timer son NULL) o COOLER_ERR_HAL (no se pudo reiniciar el PWM).
 */
Cooler_Status_t Cooler_SafeState(Cooler_t *dev);

/**
 * @brief Avanza el arranque asistido sin bloquear.
 * @details Cuando termina el tiempo del arranque asistido, pasa del 100 % inicial al duty pedido.
 * @note Llamar en cada vuelta del bucle principal.
 * @param[in,out] dev Instancia del ventilador.
 */
void Cooler_Process(Cooler_t *dev);

/**
 * @brief Activa el arranque asistido.
 * @param[in,out] dev Instancia del ventilador.
 * @param[in]     ms  Duración en ms del 100 % inicial (0 lo desactiva).
 */
void Cooler_SetKickStart(Cooler_t *dev, uint32_t ms);

/**
 * @brief Indica si se está aplicando el 100 % del arranque asistido.
 * @param[in] dev Instancia del ventilador.
 * @return true mientras dura el arranque asistido.
 */
bool Cooler_IsKicking(const Cooler_t *dev);

/**
 * @brief Cambia la frecuencia del PWM en caliente (ajusta PSC y ARR) y reaplica el duty actual.
 * @details Calcula el reloj real del timer (el doble de PCLK si el prescaler del bus no es 1). Elige PSC para
 *          que ARR entre en 16 bits. Útil para encontrar la frecuencia que tolera cada ventilador.
 * @param[in,out] dev Instancia del ventilador.
 * @param[in]     hz  Frecuencia deseada en Hz (debe dar al menos 100 pasos de resolución).
 * @return COOLER_OK, COOLER_ERR_PARAM (frecuencia fuera de rango) o COOLER_ERR_NOT_INIT.
 */
Cooler_Status_t Cooler_SetFrequency(Cooler_t *dev, uint32_t hz);

/**
 * @brief Devuelve la frecuencia actual del PWM.
 * @param[in] dev Instancia del ventilador.
 * @return Frecuencia en Hz (0 si el driver no se inicializó).
 */
uint32_t Cooler_GetFrequency(const Cooler_t *dev);

/**
 * @brief Define el duty mínimo de funcionamiento.
 * @details Un valor inválido (NaN o negativo) se toma como 0 y uno mayor que 100 como 100.
 * @param[in,out] dev     Instancia del ventilador.
 * @param[in]     percent Duty mínimo en % (0-100).
 */
void Cooler_SetMinDuty(Cooler_t *dev, float percent);

/**
 * @brief Devuelve el último duty pedido (% de ventilador encendido).
 * @details Es el valor pedido por el control, no el aplicado en el instante: durante el arranque asistido
 *          el ventilador está al 100 % aunque aquí se devuelva el duty pedido.
 * @param[in] dev Instancia del ventilador.
 * @return Último duty pedido en %; 100 si dev es NULL.
 */
float Cooler_GetDuty(const Cooler_t *dev);

/**
 * @brief Autocontrol: el timer y el canal deben estar habilitados y el registro de comparación debe
 *        coincidir con el duty aplicado.
 * @param[in,out] dev Instancia del ventilador.
 * @return COOLER_OK o COOLER_ERR_TIMER / COOLER_ERR_NOT_INIT.
 */
Cooler_Status_t Cooler_SelfCheck(Cooler_t *dev);

/**
 * @brief Texto legible de un código de estado.
 * @param[in] status Código de estado.
 * @return Cadena constante con la descripción (nunca NULL).
 */
const char *Cooler_StatusToString(Cooler_Status_t status);

#ifdef __cplusplus
}
#endif

#endif /* COOLER_MOSFET_STM32_H */
