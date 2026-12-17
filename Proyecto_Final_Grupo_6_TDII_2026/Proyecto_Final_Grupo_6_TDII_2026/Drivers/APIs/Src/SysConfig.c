/**
 * @file SysConfig.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación de la configuración del sistema: reloj, GPIO, DMA y periféricos de la HAL.
 * @details Contiene la definición de los manejadores de los periféricos y las funciones de inicialización
 *          que antes estaban en main.c, sin cambios en su contenido. SysConfig_Init() las llama en el mismo
 *          orden que el main.c original.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  Que contiene
 *  ------------
 *  Todo lo que depende de la HAL y de la configuracion de CubeMX, en un solo lugar, para que
 *  main.c quede solo con el arranque y el lazo principal:
 *    - Los manejadores (handles) de los perifericos: hadc1, hi2c1, hspi3, etc.
 *    - SystemClock_Config(): reloj del sistema.
 *    - Una funcion MX_xxx_Init() por periferico.
 *    - SysConfig_Init(): llama a todo lo anterior en el orden correcto.
 *
 *  Las funciones MX_xxx_Init() son las que genero CubeMX y no se modificaron. Los modulos del
 *  proyecto siguen usando los manejadores con "extern", igual que antes.
 *
 *  Resumen de la configuracion
 *  ---------------------------
 *    Reloj      HSE 8 MHz (bypass, del ST-LINK) -> PLL (M=4, N=180, P=2) -> 180 MHz
 *               Over-Drive activo, latencia de flash 5
 *               APB1 = 45 MHz (timers a 90 MHz), APB2 = 90 MHz
 *    ADC1       canal 3 (PA3), 12 bits, disparado por TIM2, DMA continuo: microfono
 *    TIM2       10 kHz (PSC 89, ARR 99), genera el disparo (TRGO) del ADC
 *    TIM3       tick de 1 us (PSC 89, ARR 65535): base de tiempos del 1-Wire (DS18B20)
 *    TIM4       PWM de 25 kHz (ARR 3599, sin prescaler): ventilador
 *    I2C1       100 kHz: sensores y RTC
 *    SPI3       prescaler 256 (unos 175 kHz): tarjeta SD
 *    SPI5       prescaler 8 (11,25 MHz): pantalla TFT
 *    USART3     115200 8N1: consola (puerto virtual del ST-LINK)
 *    USART6     115200 8N1: Bluetooth (HC-05)
 *    DMA2       stream 0: ADC1, prioridad 0
 *    EXTI       encoder y pulsador, prioridad 3
 *
 *  Orden de la inicializacion
 *  --------------------------
 *  Se respeta el orden original: HAL_Init, reloj, GPIO, DMA, USART3, I2C1, SPI3, SPI5, FatFS,
 *  TIM3, TIM4, ADC1, TIM2 y USART6. La inicializacion del DMA va antes que la del ADC porque el
 *  ADC usa el DMA.
 *
 *  Importante: regenerar el codigo desde CubeMX
 *  --------------------------------------------
 *  CubeMX reescribe main.c y vuelve a agregar estas mismas funciones y manejadores, lo que da
 *  errores de definicion multiple. Despues de regenerar hay que volver a dejar main.c como esta
 *  ahora (ver el aviso en main.c). Los cambios de configuracion hechos en CubeMX hay que pasarlos
 *  a este archivo a mano.
 * ============================================================================
 */

#include "SysConfig.h"
#include "main.h"
#include "fatfs.h"

/* ------------------------------------------------------------------------- */
/* Manejadores de los perifericos (definicion; la declaracion esta en SysConfig.h) */
/* ------------------------------------------------------------------------- */
ADC_HandleTypeDef hadc1;        /* ADC1: microfono */
DMA_HandleTypeDef hdma_adc1;    /* DMA2 stream 0 que atiende al ADC1 */

I2C_HandleTypeDef hi2c1;        /* I2C1: sensores y RTC */

SPI_HandleTypeDef hspi3;        /* SPI3: tarjeta SD */
SPI_HandleTypeDef hspi5;        /* SPI5: pantalla TFT */

TIM_HandleTypeDef htim2;        /* TIM2: disparo del ADC */
TIM_HandleTypeDef htim3;        /* TIM3: tick de 1 us del 1-Wire */
TIM_HandleTypeDef htim4;        /* TIM4: PWM del ventilador */

UART_HandleTypeDef huart3;      /* USART3: consola */
UART_HandleTypeDef huart6;      /* USART6: Bluetooth */


/* ------------------------------------------------------------------------- */
/* Reloj del sistema */
/* ------------------------------------------------------------------------- */
/* ---- SystemClock_Config ----
 * Configura el reloj: el oscilador externo HSE (8 MHz, en modo bypass porque lo entrega el ST-LINK)
 * alimenta el PLL, que lo multiplica hasta 180 MHz. Activa el modo Over-Drive, necesario para llegar
 * a 180 MHz, y reparte el reloj a los buses: AHB a 180 MHz, APB1 a 45 MHz y APB2 a 90 MHz. Los timers
 * de APB1 reciben el doble (90 MHz). Si algun paso falla llama a Error_Handler. */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /* Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /* Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_BYPASS;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 180;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 7;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /* Activate the Over-Drive mode
  */
  if (HAL_PWREx_EnableOverDrive() != HAL_OK)
  {
    Error_Handler();
  }

  /* Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* GPIO */
/* ------------------------------------------------------------------------- */
/* ---- MX_GPIO_Init ----
 * Habilita los relojes de todos los puertos y configura los pines: salidas (CS y control de la
 * pantalla, CS de la SD, LED, linea del DS18B20), entradas (pulsador, estado del Bluetooth, USB),
 * las interrupciones externas del encoder y los pines de Ethernet (RMII), que el proyecto no usa.
 * Antes fija el nivel inicial de las salidas: los chip select en alto (sin seleccionar) y los LED
 * apagados. */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOE_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOG_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOF, TFT_CS_Pin|TFT_RST_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(TFT_DC_GPIO_Port, TFT_DC_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(DS18B20_DQ_GPIO_Port, DS18B20_DQ_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(LD1_GPIO_Port, LD1_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOB, LD2_Pin|LD3_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(SD_CS_GPIO_Port, SD_CS_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(USB_PowerSwitchOn_GPIO_Port, USB_PowerSwitchOn_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin : USER_BTN_Pin */
  GPIO_InitStruct.Pin = USER_BTN_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(USER_BTN_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : RMII_MDC_Pin RMII_RXD0_Pin RMII_RXD1_Pin */
  GPIO_InitStruct.Pin = RMII_MDC_Pin|RMII_RXD0_Pin|RMII_RXD1_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  GPIO_InitStruct.Alternate = GPIO_AF11_ETH;
  HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

  /*Configure GPIO pins : RMII_REF_CLK_Pin RMII_MDIO_Pin RMII_CRS_DV_Pin */
  GPIO_InitStruct.Pin = RMII_REF_CLK_Pin|RMII_MDIO_Pin|RMII_CRS_DV_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  GPIO_InitStruct.Alternate = GPIO_AF11_ETH;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /*Configure GPIO pins : TFT_CS_Pin TFT_DC_Pin TFT_RST_Pin */
  GPIO_InitStruct.Pin = TFT_CS_Pin|TFT_DC_Pin|TFT_RST_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOF, &GPIO_InitStruct);

  /*Configure GPIO pin : ENC_SW_Pin */
  GPIO_InitStruct.Pin = ENC_SW_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(ENC_SW_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : ENC_DT_Pin ENC_CLK_Pin */
  GPIO_InitStruct.Pin = ENC_DT_Pin|ENC_CLK_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_RISING_FALLING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOE, &GPIO_InitStruct);

  /*Configure GPIO pin : DS18B20_DQ_Pin */
  GPIO_InitStruct.Pin = DS18B20_DQ_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_OD;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(DS18B20_DQ_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : LD1_Pin */
  GPIO_InitStruct.Pin = LD1_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LD1_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : LD2_Pin LD3_Pin */
  GPIO_InitStruct.Pin = LD2_Pin|LD3_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /*Configure GPIO pin : BT_STATE_Pin */
  GPIO_InitStruct.Pin = BT_STATE_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(BT_STATE_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : RMII_TXD1_Pin */
  GPIO_InitStruct.Pin = RMII_TXD1_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  GPIO_InitStruct.Alternate = GPIO_AF11_ETH;
  HAL_GPIO_Init(RMII_TXD1_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : SD_CS_Pin */
  GPIO_InitStruct.Pin = SD_CS_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(SD_CS_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : USB_PowerSwitchOn_Pin */
  GPIO_InitStruct.Pin = USB_PowerSwitchOn_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(USB_PowerSwitchOn_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : USB_OverCurrent_Pin */
  GPIO_InitStruct.Pin = USB_OverCurrent_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(USB_OverCurrent_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : RMII_TX_EN_Pin RMII_TXD0_Pin */
  GPIO_InitStruct.Pin = RMII_TX_EN_Pin|RMII_TXD0_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  GPIO_InitStruct.Alternate = GPIO_AF11_ETH;
  HAL_GPIO_Init(GPIOG, &GPIO_InitStruct);

  /* EXTI interrupt init*/
  HAL_NVIC_SetPriority(EXTI9_5_IRQn, 3, 0);
  HAL_NVIC_EnableIRQ(EXTI9_5_IRQn);

  HAL_NVIC_SetPriority(EXTI15_10_IRQn, 3, 0);
  HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);
}

/* ------------------------------------------------------------------------- */
/* DMA */
/* ------------------------------------------------------------------------- */
/* ---- MX_DMA_Init ----
 * Habilita el reloj de DMA2 y la interrupcion del stream 0, que atiende al ADC1 del microfono, con la
 * prioridad mas alta (0). */
static void MX_DMA_Init(void)
{
  /* DMA controller clock enable */
  __HAL_RCC_DMA2_CLK_ENABLE();

  /* DMA interrupt init */
  /* DMA2_Stream0_IRQn interrupt configuration */
  HAL_NVIC_SetPriority(DMA2_Stream0_IRQn, 0, 0);
  HAL_NVIC_EnableIRQ(DMA2_Stream0_IRQn);
}

/* ------------------------------------------------------------------------- */
/* USART3 (consola) */
/* ------------------------------------------------------------------------- */
/* ---- MX_USART3_UART_Init ----
 * Consola por el puerto virtual del ST-LINK: 115200 baudios, 8 bits, sin paridad, 1 bit de stop. */
static void MX_USART3_UART_Init(void)
{
  huart3.Instance = USART3;
  huart3.Init.BaudRate = 115200;
  huart3.Init.WordLength = UART_WORDLENGTH_8B;
  huart3.Init.StopBits = UART_STOPBITS_1;
  huart3.Init.Parity = UART_PARITY_NONE;
  huart3.Init.Mode = UART_MODE_TX_RX;
  huart3.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart3.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart3) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* I2C1 */
/* ------------------------------------------------------------------------- */
/* ---- MX_I2C1_Init ----
 * Bus I2C de los sensores y el RTC: 100 kHz, direcciones de 7 bits, filtro analogico activado y
 * filtro digital desactivado. */
static void MX_I2C1_Init(void)
{
  hi2c1.Instance = I2C1;
  hi2c1.Init.ClockSpeed = 100000;
  hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2;
  hi2c1.Init.OwnAddress1 = 0;
  hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c1.Init.OwnAddress2 = 0;
  hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK)
  {
    Error_Handler();
  }

  /* Configure Analogue filter
  */
  if (HAL_I2CEx_ConfigAnalogFilter(&hi2c1, I2C_ANALOGFILTER_ENABLE) != HAL_OK)
  {
    Error_Handler();
  }

  /* Configure Digital filter
  */
  if (HAL_I2CEx_ConfigDigitalFilter(&hi2c1, 0) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* SPI3 (tarjeta SD) */
/* ------------------------------------------------------------------------- */
/* ---- MX_SPI3_Init ----
 * SPI de la tarjeta SD, modo maestro, 8 bits, modo 0 (reposo en bajo, muestreo en el primer flanco),
 * chip select por software. Arranca con prescaler 256 (unos 175 kHz), valido para inicializar una
 * tarjeta SD, que exige 400 kHz o menos. */
static void MX_SPI3_Init(void)
{
  /* SPI3 parameter configuration*/
  hspi3.Instance = SPI3;
  hspi3.Init.Mode = SPI_MODE_MASTER;
  hspi3.Init.Direction = SPI_DIRECTION_2LINES;
  hspi3.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi3.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi3.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi3.Init.NSS = SPI_NSS_SOFT;
  hspi3.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_256;
  hspi3.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi3.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi3.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi3.Init.CRCPolynomial = 10;
  if (HAL_SPI_Init(&hspi3) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* SPI5 (pantalla TFT) */
/* ------------------------------------------------------------------------- */
/* ---- MX_SPI5_Init ----
 * SPI de la pantalla, modo maestro, 8 bits, modo 0, chip select por software. Prescaler 8 sobre el
 * reloj de 90 MHz de APB2: 11,25 MHz. */
static void MX_SPI5_Init(void)
{
  /* SPI5 parameter configuration*/
  hspi5.Instance = SPI5;
  hspi5.Init.Mode = SPI_MODE_MASTER;
  hspi5.Init.Direction = SPI_DIRECTION_2LINES;
  hspi5.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi5.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi5.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi5.Init.NSS = SPI_NSS_SOFT;
  hspi5.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_8;
  hspi5.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi5.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi5.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi5.Init.CRCPolynomial = 10;
  if (HAL_SPI_Init(&hspi5) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* TIM2 (disparo del ADC) */
/* ------------------------------------------------------------------------- */
/* ---- MX_TIM2_Init ----
 * Timer que marca el ritmo de muestreo del microfono: 90 MHz / 90 / 100 = 10 kHz. Su evento de
 * actualizacion se emite como disparo (TRGO) hacia el ADC. Solo se configura aqui: lo arranca
 * Mic_Init. */
static void MX_TIM2_Init(void)
{
  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};

  htim2.Instance = TIM2;
  htim2.Init.Prescaler = 89;
  htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim2.Init.Period = 99;
  htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim2, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_UPDATE;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* TIM3 (1-Wire) */
/* ------------------------------------------------------------------------- */
/* ---- MX_TIM3_Init ----
 * Contador libre con tick de 1 microsegundo (90 MHz / 90) y 16 bits, que usa el driver del DS18B20
 * para los tiempos del protocolo 1-Wire. */
static void MX_TIM3_Init(void)
{
  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};

  htim3.Instance = TIM3;
  htim3.Init.Prescaler = 89;
  htim3.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim3.Init.Period = 65535;
  htim3.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim3.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim3) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim3, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* TIM4 (PWM del ventilador) */
/* ------------------------------------------------------------------------- */
/* ---- MX_TIM4_Init ----
 * PWM del ventilador por el canal 1: 90 MHz / 3600 = 25 kHz, con polaridad baja. El pulso inicial
 * (3600) es mayor que el periodo (3599), por lo que el canal queda siempre activo hasta que el
 * driver del ventilador carga otro duty (con la etapa de potencia, eso corresponde al ventilador
 * al 100 %). Al final llama a HAL_TIM_MspPostInit para configurar el pin de salida. */
static void MX_TIM4_Init(void)
{
  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};

  htim4.Instance = TIM4;
  htim4.Init.Prescaler = 0;
  htim4.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim4.Init.Period = 3599;
  htim4.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim4.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;
  if (HAL_TIM_PWM_Init(&htim4) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim4, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 3600;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_LOW;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim4, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }

  HAL_TIM_MspPostInit(&htim4);
}

/* ------------------------------------------------------------------------- */
/* ADC1 (microfono) */
/* ------------------------------------------------------------------------- */
/* ---- MX_ADC1_Init ----
 * ADC del microfono: 12 bits, un solo canal (canal 3), sin escaneo ni modo continuo, disparado por
 * el flanco de subida del TRGO de TIM2, con 84 ciclos de muestreo y peticiones continuas de DMA
 * (necesario para que el DMA siga funcionando de forma circular). */
static void MX_ADC1_Init(void)
{
  ADC_ChannelConfTypeDef sConfig = {0};

  /* Configure the global features of the ADC (Clock, Resolution, Data Alignment and number of conversion)
  */
  hadc1.Instance = ADC1;
  hadc1.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV4;
  hadc1.Init.Resolution = ADC_RESOLUTION_12B;
  hadc1.Init.ScanConvMode = DISABLE;
  hadc1.Init.ContinuousConvMode = DISABLE;
  hadc1.Init.DiscontinuousConvMode = DISABLE;
  hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_RISING;
  hadc1.Init.ExternalTrigConv = ADC_EXTERNALTRIGCONV_T2_TRGO;
  hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
  hadc1.Init.NbrOfConversion = 1;
  hadc1.Init.DMAContinuousRequests = ENABLE;
  hadc1.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
  if (HAL_ADC_Init(&hadc1) != HAL_OK)
  {
    Error_Handler();
  }

  /* Configure for the selected ADC regular channel its corresponding rank in the sequencer and its sample time.
  */
  sConfig.Channel = ADC_CHANNEL_3;
  sConfig.Rank = 1;
  sConfig.SamplingTime = ADC_SAMPLETIME_84CYCLES;
  if (HAL_ADC_ConfigChannel(&hadc1, &sConfig) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* USART6 (Bluetooth) */
/* ------------------------------------------------------------------------- */
/* ---- MX_USART6_UART_Init ----
 * UART del modulo Bluetooth HC-05: 115200 baudios, 8 bits, sin paridad, 1 bit de stop. */
static void MX_USART6_UART_Init(void)
{
  huart6.Instance = USART6;
  huart6.Init.BaudRate = 115200;
  huart6.Init.WordLength = UART_WORDLENGTH_8B;
  huart6.Init.StopBits = UART_STOPBITS_1;
  huart6.Init.Parity = UART_PARITY_NONE;
  huart6.Init.Mode = UART_MODE_TX_RX;
  huart6.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart6.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart6) != HAL_OK)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* Inicializacion completa */
/* ------------------------------------------------------------------------- */
/* ---- SysConfig_Init ----
 * Inicializa la HAL, el reloj y todos los perifericos, en el mismo orden que el main.c original.
 * MX_FATFS_Init no es de la HAL sino de la capa FatFS (la genera CubeMX en fatfs.c); se deja en su
 * lugar de la secuencia original. Se llama una sola vez, al principio de main. */
void SysConfig_Init(void)
{
    HAL_Init();                 /* flash, SysTick y NVIC */
    SystemClock_Config();       /* 180 MHz */

    MX_GPIO_Init();
    MX_DMA_Init();
    MX_USART3_UART_Init();
    MX_I2C1_Init();
    MX_SPI3_Init();
    MX_SPI5_Init();
    MX_FATFS_Init();
    MX_TIM3_Init();
    MX_TIM4_Init();
    MX_ADC1_Init();
    MX_TIM2_Init();
    MX_USART6_UART_Init();
}
