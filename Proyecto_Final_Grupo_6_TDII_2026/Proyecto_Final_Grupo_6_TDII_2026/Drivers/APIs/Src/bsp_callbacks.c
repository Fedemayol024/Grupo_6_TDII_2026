/**
 * @file bsp_callbacks.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Único lugar donde se definen los callbacks de interrupción de la HAL.
 * @details Reúne los callbacks de UART, EXTI y ADC con DMA, que la HAL declara como __weak y que no pueden
 *          definirse en dos archivos. Cada uno solo reenvía el evento a los módulos interesados (consola,
 *          Bluetooth, encoder y micrófono); cada módulo ignora las instancias que no son suyas.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Por que existe este archivo
 *  ---------------------------
 *  La HAL de ST atiende las interrupciones en sus propias funciones (HAL_UART_IRQHandler,
 *  HAL_ADC_IRQHandler, etc.) y al terminar un evento llama a un "callback" que el usuario puede
 *  redefinir. Esos callbacks estan declarados como __weak: si el usuario define uno con el mismo
 *  nombre, reemplaza al de la HAL. Pero solo puede haber UNA definicion por nombre en todo el
 *  proyecto. Si cada modulo definiera el suyo (por ejemplo, la consola y el Bluetooth ambos con
 *  HAL_UART_RxCpltCallback), el enlazador daria error de definicion multiple.
 *
 *  La solucion es centralizarlos aca: cada callback se define una sola vez y llama, en cadena, a la
 *  funcion de cada modulo que necesita enterarse.
 *
 *  Como se evita que un modulo reaccione a un evento ajeno
 *  -------------------------------------------------------
 *  El callback de la UART se llama para CUALQUIER UART (la consola en USART3 y el Bluetooth en
 *  USART6). Cada funcion que se invoca desde aca compara el manejador recibido con el suyo y se
 *  ignora si no coincide, por eso se las puede llamar todas sin condicionar.
 *
 *  Contexto de ejecucion: INTERRUPCION
 *  -----------------------------------
 *  Todo lo que hay en este archivo corre dentro de una interrupcion. Por eso las funciones que se
 *  llaman son cortas y solo mueven datos a buffers o activan banderas; la logica pesada corre
 *  despues, en el lazo principal. No se debe agregar aca nada lento ni bloqueante (printf, esperas,
 *  acceso a la SD, etc.) y, por el diseno, estas funciones no escriben en la estructura de datos
 *  compartidos.
 *
 *  Resumen de callbacks
 *  --------------------
 *    HAL_UART_RxCpltCallback       llego un byte por UART      -> consola, Bluetooth
 *    HAL_UART_TxCpltCallback       termino de enviarse          -> consola
 *    HAL_UART_ErrorCallback        error de UART                -> consola, Bluetooth
 *    HAL_GPIO_EXTI_Callback        flanco en un pin con EXTI    -> encoder KY-040
 *    HAL_ADC_ConvHalfCpltCallback  DMA lleno la 1.a mitad       -> microfono
 *    HAL_ADC_ConvCpltCallback      DMA lleno la 2.a mitad       -> microfono
 * ============================================================================
 */

#include "main.h"
#include <uart_STM32.h>
#include "task_hmi.h"
#include "task_mic.h"
#include "task_bt.h"

/* ========================================================================== */
/*  1. UART (consola y Bluetooth)                                             */
/* ========================================================================== */

/*
 * Se llama cuando la HAL termina de recibir un byte (recepcion por interrupcion).
 * Primero lo atiende el driver de la consola (USART3), que deja el byte disponible para que el lazo
 * principal lo lea con UART_Driver_ReadChar(). Despues se avisa al Bluetooth (USART6) si esta
 * habilitado.
 */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    UART_Driver_RxHandler(huart);
#if BT_ENABLE
    Bt_RxCallback(huart);
#endif
}

/*
 * Se llama cuando la HAL termina de transmitir lo pedido. Solo le interesa a la consola: con esto su
 * driver sabe que termino el envio y puede seguir con lo que quede pendiente (printf no bloqueante).
 */
void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart)
{
    UART_Driver_TxHandler(huart);
}

/*
 * Se llama ante un error de la UART (desborde, ruido, trama, paridad). Cada driver registra el error
 * y la recuperacion de la recepcion se completa desde el lazo principal (UART_Driver_Process y
 * Bt_Poll).
 */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    UART_Driver_ErrorHandler(huart);
#if BT_ENABLE
    Bt_ErrorCallback(huart);
#endif
}

/* ========================================================================== */
/*  2. EXTI (encoder rotativo)                                                */
/* ========================================================================== */

/* Encoder KY-040: CLK, DT y SW disparan EXTI */
/* Los tres pines del encoder (giro CLK y DT, pulsador SW) generan interrupcion externa; la HAL llama
 * a este callback con el numero de pin que cambio. HMI_EncoderIRQ() lo cuenta y lo pasa al driver
 * del encoder, que decide si fue un giro o un clic. */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
    HMI_EncoderIRQ(GPIO_Pin);
}

/* ========================================================================== */
/*  3. ADC con DMA (microfono)                                                */
/* ========================================================================== */

#if MIC_ENABLE
/*
 * El ADC1, disparado por TIM2 a 10 kHz, escribe sus muestras por DMA en un buffer circular. La HAL
 * avisa dos veces por vuelta del buffer: al llenarse la primera mitad y al llenarse la segunda.
 * Mic_DmaHalfCplt() y Mic_DmaCplt() solo activan una bandera; el calculo del nivel de ruido lo hace
 * despues Mic_Poll() en el lazo principal, mientras el DMA sigue llenando la otra mitad.
 */
/* Microfono: el DMA del ADC1 avisa al llenar la primera y la segunda mitad del buffer */
void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
    Mic_DmaHalfCplt(hadc);      /* primera mitad del buffer lista */
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    Mic_DmaCplt(hadc);          /* segunda mitad del buffer lista */
}
#endif
