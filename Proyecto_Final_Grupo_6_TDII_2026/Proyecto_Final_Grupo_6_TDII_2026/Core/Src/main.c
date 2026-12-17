/* USER CODE BEGIN Header */
/**
 ******************************************************************************
 * @file           main.c
 * @author         Mamani Flores Carlos (UTN FRT)
 * @brief          Punto de entrada: arranque del sistema y lazo principal.
 * @details        Inicializa la HAL y los periféricos (SysConfig_Init), la aplicación (Bringup_Init) y
 *                 ejecuta el super-loop (Bringup_Run). Toda la configuración de la HAL está en
 *                 SysConfig.c.
 * @warning        No regenerar el código desde CubeMX sin revisar este archivo: CubeMX reescribe main.c
 *                 con sus propias funciones de inicialización y los manejadores quedan definidos dos
 *                 veces (en main.c y en SysConfig.c). Después de regenerar hay que volver a dejar este
 *                 main.c, y pasar a SysConfig.c los cambios de configuración hechos en CubeMX.
 * @version        1.0
 * @date           2026
 ******************************************************************************
 */
/* USER CODE END Header */

#include "main.h"
#include "SysConfig.h"

/* USER CODE BEGIN Includes */
#include "bringup.h"
/* USER CODE END Includes */

/**
 * @brief  Punto de entrada de la aplicacion.
 * @retval int Nunca retorna.
 */
int main(void)
{
  SysConfig_Init();          /* HAL, reloj y perifericos */

  /* USER CODE BEGIN 2 */
  Bringup_Init();            /* aplicacion: modulos y estado inicial */
  /* USER CODE END 2 */

  /* Infinite loop */
  while (1)
  {
    /* USER CODE BEGIN 3 */
    Bringup_Run();           /* una vuelta del super-loop */
    /* USER CODE END 3 */
  }
}

/**
 * @brief  Se ejecuta ante un error de la HAL.
 * @details Deshabilita las interrupciones, enciende el LED de error (LD3) y se queda en un bucle
 *          infinito. Si el watchdog ya esta iniciado, el bucle termina en un reinicio.
 * @retval None
 */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  HAL_GPIO_WritePin(LD3_GPIO_Port, LD3_Pin, GPIO_PIN_SET);
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}

#ifdef USE_FULL_ASSERT
/**
 * @brief  Informa el archivo y la linea donde fallo un assert_param.
 * @param  file: nombre del archivo fuente.
 * @param  line: numero de linea.
 * @retval None
 */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
