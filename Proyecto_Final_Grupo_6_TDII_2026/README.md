# Datalogger STM32 (NUCLEO-F439ZI)

Datalogger educativo de temperatura, humedad, presión, luz y ruido, con control automático de un ventilador, registro en tarjeta SD, pantalla local y enlace Bluetooth con una aplicación de PC.

Proyecto de **Técnicas Digitales 2**, UTN FRT, grupo 6.


| Integrante | Legajo |
| :--- | :---: |
| Machin, Santino | 53033 |
| Mamani Flores, Carlos | 52797 |
| Mayol, Federico | 55764 |
| Cusi, Lucas Emanuel | 52769 |

**Cátedra:** Ing. Rubén Darío Mansilla (Profesor) — Ing. Lucas Abdala (ATTP).

Está escrito en C con STM32CubeIDE y la HAL de ST, sin sistema operativo: un lazo principal cooperativo (`while (1)`) que ejecuta una máquina de estados y atiende los servicios en cada vuelta, con un watchdog independiente (IWDG).

## Qué hace

- Mide cada segundo: temperatura y humedad (HTU21), presión y temperatura (BMP180), luz (BH1750), hora (RTC DS3231) y nivel de ruido (micrófono KY-038). El DS18B20 (temperatura del líquido) es opcional y viene desactivado.
- Controla un ventilador de 2 hilos por PWM: enciende en la consigna, apaga 1 °C por debajo y sube la velocidad en forma proporcional hasta el 100 %.
- Guarda un registro en CSV (`DATOS.CSV`) en una tarjeta SD y manda la misma línea por Bluetooth.
- Muestra los datos en una pantalla TFT y se maneja con un encoder con pulsador (consigna, ventilador, hora, SD).
- Si un sensor o la SD fallan, el sistema sigue funcionando en **modo degradado** y reintenta; las fallas críticas llevan el ventilador al estado seguro (100 %) y reinician la placa.
- Una aplicación de PC en Python muestra los datos en vivo y permite mandar comandos.

## Hardware

| Función | Componente | Conexión |
| --- | --- | --- |
| Microcontrolador | NUCLEO-F439ZI (Cortex-M4, 180 MHz) | |
| Hora | RTC DS3231 | I2C1 (PB8 SCL, PB9 SDA, 100 kHz) |
| Temperatura y humedad | HTU21 | I2C1 |
| Presión y temperatura | BMP180 | I2C1 |
| Luz | BH1750 | I2C1 |
| Temperatura del líquido (opcional) | DS18B20 | 1-Wire, base de tiempo TIM3 (tick de 1 µs) |
| Ruido | Micrófono KY-038, salida AO | PA3 (ADC1 canal 3), alimentado con 3,3 V |
| Registro | Módulo MicroSD | SPI3 (PC10, PC11, PC12), CS en PD14 |
| Pantalla | TFT ST7735 | SPI5, CS, DC y RST en GPIOF |
| Entrada local | Encoder KY-040 con pulsador | GPIOE, interrupciones externas |
| Bluetooth | HC-05 | USART6 (RX en PC7, TX en PC6), 115200 baudios |
| Consola | USART3 | Puerto virtual del ST-LINK, 115200 8N1 |
| Ventilador | Ventilador de 2 hilos, etapa con 2N2222A y MOSFET IRFZ44N, diodo BA157 | PWM de TIM4 canal 1 (PD12) |
| LED | Latido, SD montada, error o modo degradado | LD1, LD2 y LD3 |

La etapa de potencia del ventilador invierte la señal: con la salida del PWM en alto el ventilador está apagado, y si el pin queda flotando o en reset el ventilador gira al 100 %. Los pines completos están en el documento *Pines usados NUCLEO-F439ZI*, y el esquema de la etapa, en *Etapa de potencia del cooler*.

## Arquitectura

El firmware está organizado en cinco capas. Cada módulo tiene un `.h` (interfaz) y un `.c` (implementación).

| Capa | Módulos | Qué hace |
| --- | --- | --- |
| Aplicación | `task_mef`, `bringup`, `task_acq`, `task_ctrl`, `task_mic`, `task_bt`, `task_hmi`, `watchdog` | Máquina de estados, adquisición, control, micrófono, Bluetooth, interfaz local y watchdog |
| Servicios | `shared_data`, `error_mgr`, `time_service`, `bus_i2c`, `fmt_util` | Datos compartidos, errores, tiempos, recuperación del bus I2C y formato de números |
| Drivers de dispositivo | `cooler_mosfet_STM32`, `uart_STM32`, `bt_STM32`, `rtc_ds3231_STM32`, `htu2x_STM32`, `bmp180_STM32`, `bh1750_STM32`, `ds18b20_STM32`, `tft_st7735_STM32`, `encoder_ky040_STM32`, `spi_sdcard` | Un driver independiente por componente |
| BSP | `SysConfig`, `bsp_callbacks`, `retarget_io`, `user_diskio` | Configuración de la HAL, callbacks de interrupción, `printf` por UART y capa de FatFs |
| HAL | Generada por CubeMX | Acceso al hardware |

### Lazo principal

`main()` inicializa la HAL con `SysConfig_Init()`, la aplicación con `Bringup_Init()` y repite `Bringup_Run()`, que llama a `MEF_Update()`. Cada llamada refresca el watchdog, atiende los servicios (consola, sensores, pantalla, micrófono, Bluetooth y teclas) y ejecuta **una** etapa de la máquina de estados, así ninguna bloquea al resto.

### Máquina de estados

```
RESET -> INIT -> IDLE -> ADQUISICION -> CONTROL -> REGISTRO -> COMUNICACION -> CIERRE -> IDLE
                   ^                                                             |
                   +------------------------- ERROR <--- (errores nuevos) -------+
```

Una vez por segundo se recorre el ciclo. Cada etapa se mide contra un presupuesto de tiempo; si lo supera se anota un aviso informativo (`E_TIMEOUT_STEP`).

| Etapa | Presupuesto |
| --- | --- |
| Adquisición | 100 ms |
| Control | 5 ms |
| Registro | 250 ms |
| Comunicación | 50 ms |

### Manejo de errores

Las fallas se registran con `Error_Report()` y la máquina las clasifica al cerrar el ciclo:

- **Críticas** (`E_PWM_FAULT`, `E_HARDFAULT`, `E_CLOCK`): ventilador al estado seguro (100 %) y reinicio.
- **Reintentables** (`E_INIT_PERIPH`, `E_I2C_BUS`, `E_SD_MOUNT`, `E_SD_WRITE`): se cuentan por causa; al llegar a 3 reintentos seguidos el sistema pasa a modo degradado. Si el bus I2C queda con SDA en bajo, se reinicia.
- **Informativas** (`E_TIMEOUT_STEP`, `E_WDT_RESET`): solo se registran.

Si ningún sensor de aire es válido, el ventilador va al 100 % y se reporta `E_TEMP_ALL_INVALID`. El IWDG (3000 ms nominales) se inicia al terminar INIT y se refresca en cada vuelta; la causa del último reinicio queda registrada y se muestra en pantalla y en el CSV.

## Estructura del repositorio

```
Core/                  Código generado por CubeMX (main.c, main.h, interrupciones, MSP)
Drivers/
  APIs/
    Inc/               Encabezados (.h) de todos los módulos propios
    Src/               Implementaciones (.c) de todos los módulos propios
FATFS/                 FatFs (fatfs.c generado por CubeMX)
PC/                    Aplicación de PC (datalogger_app.py, index.html, requirements.txt)
```

Los módulos propios, de cualquier capa, están en `Drivers/APIs/Inc` y `Drivers/APIs/Src`; la división por capas de la tabla anterior es lógica.

## Tablero impreso en 3D

El ensamble de Fusion 360 (`.f3d`), los STEP de todos los componentes con sus links de descarga, los archivos de impresión (`.3mf` y `.stl`), las plantillas de prueba y el mapa de las guías de cables están en [`Tablero_3D/`](Tablero_3D). Su README explica cómo abrir cada cosa y de dónde se descargó cada modelo.

## Compilar y cargar

1. Abrir el proyecto en **STM32CubeIDE**.
2. Verificar que `Drivers/APIs/Inc` figure en *Project > Properties > C/C++ General > Paths and Symbols > Includes* y que `Drivers/APIs/Src` figure en *Source Location*. Si falta cualquiera de las dos, el compilador no encuentra los archivos.
3. Compilar y cargar a la NUCLEO-F439ZI por el ST-LINK.
4. Abrir la consola serie (USART3, 115200 8N1) para ver los mensajes de arranque.

> **No regenerar el código desde CubeMX sin revisar `main.c`.** Toda la configuración de la HAL (reloj, GPIO, DMA y periféricos) está en `SysConfig.c`. Si CubeMX regenera `main.c`, vuelve a agregar sus propias funciones de inicialización y los manejadores quedan definidos dos veces. Después de regenerar hay que dejar `main.c` como estaba, y pasar a `SysConfig.c` a mano los cambios hechos en CubeMX.

### Configuración de CubeMX (resumen)

| Elemento | Valor |
| --- | --- |
| Reloj | HSE de 8 MHz (bypass) con PLL: 180 MHz; APB1 45 MHz, APB2 90 MHz |
| ADC1 | Canal 3, 12 bits, disparado por TIM2, DMA circular (media palabra) |
| TIM2 | 10 kHz (PSC 89, ARR 99), TRGO por actualización |
| TIM3 | Tick de 1 µs (PSC 89, ARR 65535), base de tiempo del 1-Wire |
| TIM4 | PWM de 25 kHz (ARR 3599, sin prescaler) en CubeMX; el firmware lo lleva a 50 Hz al arrancar |
| I2C1 | 100 kHz |
| SPI3 / SPI5 | Prescaler 256 (SD, arranca lento) y prescaler 8 (pantalla) |
| USART3 / USART6 | 115200 baudios, 8N1 |

### Opciones de compilación

Se pueden redefinir en *Preprocessor Symbols* o antes de incluir cada archivo.

| Símbolo | Por defecto | Efecto |
| --- | --- | --- |
| `BRINGUP_FAN` | 1 | Incluye el ventilador y sus pruebas por consola. Con 0 el proyecto no compila |
| `ACQ_USE_DS18B20` | 0 | Compila el soporte del DS18B20 (requiere TIM3 a 1 MHz) |
| `CTRL_DS18B20_AS_BACKUP` | 0 | Usa el DS18B20 como último respaldo del control |
| `BT_ENABLE` | 1 | Compila el Bluetooth |
| `MIC_ENABLE` | 1 | Compila el medidor de ruido (requiere ADC1 y TIM2 configurados) |
| `WDG_TIMEOUT_MS` | 3000 | Timeout nominal del watchdog |
| `MEF_TRACE` | 0 | Imprime cada transición de estado |
| `HMI_DEBUG_ENC` | 1 | Imprime `[ENC]` por consola con cada interrupción del encoder (poner 0 para uso normal) |

### Parámetros del control

| Parámetro | Valor | Significado |
| --- | --- | --- |
| Consigna inicial | 35 °C | Rango permitido: 25 a 60 °C |
| `CTRL_HYST_C` | 1 °C | El ventilador se apaga a consigna menos este valor |
| `CTRL_BAND_C` | 10 °C | Grados sobre la consigna para llegar al 100 % |
| `CTRL_DUTY_MIN` | 20 % | Duty mínimo con el ventilador encendido |

La temperatura de control sale del HTU21 y, si falla, del BMP180.

## Uso

### Pantalla y encoder

| Acción | Vista normal | Edición de consigna | Menú |
| --- | --- | --- | --- |
| Girar | Cambia de página (Ambiente, Luz y ruido, Estado) | Consigna ±1 °C | Mueve la selección |
| Clic corto | Entra a editar la consigna | Confirma | Ejecuta la opción |
| Clic largo (0,8 s) | Abre el menú | Cancela y restaura | Vuelve a la vista |

El menú permite elegir el ventilador (automático o fijo de 0 a 100 %), pausar el registro, expulsar o montar la SD, ajustar fecha y hora, ver información del sistema y reiniciar. La edición se cancela a los 30 s sin tocar, y el menú se cierra a los 60 s.

### Consola serie (USART3)

| Tecla | Acción |
| --- | --- |
| `0` a `9` | Ventilador manual de 0 a 90 % |
| `a` | Ventilador al 100 % |
| `s` | Estado seguro del ventilador |
| `c` | Vuelve al control automático |
| `+` / `-` | Consigna +1 / −1 °C |
| `f` / `h` | Cambia la frecuencia del PWM / la fija en Hz |
| `m` | Estado del micrófono |
| `k` | Calibra el micrófono con un sonómetro de referencia |
| `b` | Estado del Bluetooth |

### Bluetooth y aplicación de PC

El HC-05 manda una línea CSV por segundo (y el encabezado al conectarse) y acepta estos comandos, de una línea terminada en CR o LF, sin distinguir mayúsculas:

| Comando | Respuesta |
| --- | --- |
| `PING` | `OK PONG` |
| `GET` | `OK <hora> tc=.. fuente=.. sp=.. fan=.. modo=.. ruido=..` |
| `SP=<grados>` | `OK SP=<n>` (se limita a 25 a 60 °C) |
| `FAN=AUTO` o `FAN=<0..100>` | `OK FAN=...` |
| `TIME=aaaa-mm-dd hh:mm:ss` | `OK TIME` (pone en hora el DS3231) |

Toda respuesta empieza con `OK` o `ERR`; las líneas de datos empiezan con un dígito. Si el pin STATE del HC-05 está conectado (etiqueta `BT_STATE` en CubeMX), el enlace lo informa ese pin; si no, se considera que hay enlace mientras lleguen bytes (en los últimos 15 s), y la aplicación debe mandar `PING` o `GET` cada pocos segundos. La transmisión bloquea el lazo unos 12 ms por registro a 115200 baudios (140 ms a 9600), por eso conviene configurar el HC-05 a 115200.

La aplicación de PC está en `PC/`:

```
pip install pyserial
python datalogger_app.py --port COM5 --baud 115200     (Windows)
python datalogger_app.py --port /dev/rfcomm0           (Linux)
python datalogger_app.py --sim                         (demostración sin hardware)
```

Abre una página local en `http://127.0.0.1:8765` con gráficos en vivo y controles, guarda una copia en `registros/` y puede abrir el `DATOS.CSV` de la tarjeta SD. El servidor solo escucha en `127.0.0.1` y valida cada comando con una lista cerrada.

## Registro en la SD

El archivo es `DATOS.CSV`. Se guarda en disco cada 5 registros, y al arrancar se anota una línea `# BOOT reset=<causa>` con la causa del último reinicio. Si la SD no monta, se reintenta tres veces cada 5 s y después cada 10 s; mientras tanto el sistema sigue funcionando en modo degradado.

Columnas del CSV (16):

| Columna | Contenido |
| --- | --- |
| `idx` | Número de registro desde el arranque |
| `fecha_hora`, `hora_valida` | Fecha y hora del RTC, y si es confiable |
| `ticks_ms` | Milisegundos desde el arranque |
| `t_ds18b20`, `t_htu21`, `t_bmp180` | Temperaturas, en °C |
| `humedad`, `presion_hpa`, `lux`, `ruido_db` | Humedad relativa (%), presión (hPa), luz (lux) y ruido (dB) |
| `valid_mask` | Máscara de sensores válidos (un bit por sensor) |
| `t_control`, `fuente` | Temperatura de control y sensor del que sale |
| `consigna`, `duty_fan` | Consigna (°C) y duty del ventilador (%) |

El ruido son dB relativos hasta que se calibre con un sonómetro (tecla `k`); aun calibrado, es un valor educativo, sin ponderación A.


## Estado y limitaciones

- Los resultados medidos en la placa están en el informe técnico (AFP8). Quedan por probar o documentar con mediciones: el menú completo de la pantalla, el reinicio forzado por el IWDG, diez arranques en frío con revisión del CSV, la opción de expulsar la SD, la cadena de respaldo HTU21 a BMP180 y el duty mínimo real del ventilador.
- El DS18B20 viene desactivado (`ACQ_USE_DS18B20 = 0`): la pantalla lo muestra en rojo o con guiones.
- Algunos códigos de error (`E_SD_MOUNT`, `E_TFT`, `E_ETH`, `E_HARDFAULT`, `E_CLOCK`) están definidos pero ningún módulo los reporta. El montaje de la SD se maneja en `bringup.c` con su propia política de reintentos.
- Los pines de Ethernet y USB quedan configurados por CubeMX, pero el proyecto no los usa.
- Un error sin tratamiento específico (por ejemplo un sensor sin respuesta) enciende el LED de error durante un ciclo.
- El ruido medido es relativo si no se calibra.

## Créditos

- Autores: Grupo 6, UTN FRT, Técnicas Digitales 2.
- HAL y CMSIS de STMicroelectronics.
- FatFs R0.12c (ChaN) como sistema de archivos.
