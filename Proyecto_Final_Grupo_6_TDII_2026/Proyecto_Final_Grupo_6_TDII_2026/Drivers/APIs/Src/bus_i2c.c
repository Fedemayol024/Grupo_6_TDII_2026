/**
 * @file bus_i2c.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Recuperación del bus I2C ante una línea SDA colgada.
 * @details Implementa la secuencia estándar de liberación del bus: pulsos de reloj por GPIO hasta que
 *          el esclavo suelta SDA, condición de STOP y reinicialización del periférico. Además permite
 *          leer el nivel de las líneas, que usa la MEF para decidir entre degradar o reiniciar.
 * @version 1.0
 * @date 2026
 */

/*
 * ============================================================================
 *  Descripcion general del modulo
 * ============================================================================
 *
 *  El problema
 *  -----------
 *  En I2C, el maestro genera el reloj (SCL) y el esclavo entrega los bits por SDA. Si el micro se
 *  reinicia (o el cable se desconecta) a mitad de un byte, el esclavo queda esperando los pulsos de
 *  reloj que faltan y puede mantener SDA en bajo. Mientras SDA este en bajo, el bus esta ocupado y
 *  ningun dispositivo responde, aunque el micro haya vuelto a arrancar.
 *
 *  La solucion (secuencia de recuperacion)
 *  ---------------------------------------
 *    1. Se apaga el periferico I2C y los pines pasan a ser GPIO comunes (open-drain con pull-up).
 *    2. Se dan hasta 9 pulsos de SCL a mano. Con 9 el esclavo termina de sacar el byte que tenia
 *       pendiente (8 bits + ACK) y suelta SDA. Se corta antes si SDA ya esta en alto.
 *    3. Se genera una condicion de STOP (SDA sube mientras SCL esta en alto) para que todos los
 *       esclavos vuelvan al estado de reposo.
 *    4. Se comprueba que SDA quedo en alto y se vuelve a inicializar el periferico I2C.
 *
 *  Uso en el proyecto
 *  ------------------
 *  task_acq.c llama a I2C_BusRecover() en dos casos: al iniciar, si SCL o SDA estan en bajo en
 *  reposo, y durante la adquisicion, cuando dos o mas dispositivos fallan en el mismo ciclo (se
 *  sospecha del bus y no de los sensores; ademas informa E_I2C_BUS y reinicia las maquinas de
 *  estado del HTU21 y del BMP180). La MEF usa I2C_ReadLines() para saber si, agotados los
 *  reintentos, SDA sigue colgada (en ese caso solo un reset ayuda) o si el bus esta libre y el
 *  problema es de los sensores.
 * ============================================================================
 */

#include "bus_i2c.h"
#include "time_service.h"

/*
 * Macros de acceso directo a las lineas como GPIO. Se usan solo durante la recuperacion, mientras
 * el periferico I2C esta apagado. Escribir 1 en una salida open-drain suelta la linea (la sube el
 * pull-up); escribir 0 la lleva a masa.
 */
#define SCL_HIGH()  HAL_GPIO_WritePin(I2C_SCL_PORT, I2C_SCL_PIN, GPIO_PIN_SET)
#define SCL_LOW()   HAL_GPIO_WritePin(I2C_SCL_PORT, I2C_SCL_PIN, GPIO_PIN_RESET)
#define SDA_HIGH()  HAL_GPIO_WritePin(I2C_SDA_PORT, I2C_SDA_PIN, GPIO_PIN_SET)
#define SDA_LOW()   HAL_GPIO_WritePin(I2C_SDA_PORT, I2C_SDA_PIN, GPIO_PIN_RESET)
#define SDA_READ()  HAL_GPIO_ReadPin(I2C_SDA_PORT, I2C_SDA_PIN)    /* lee el nivel real de la linea */

/*
 * Ejecuta la secuencia de recuperacion descripta arriba. Devuelve true solo si SDA quedo liberada
 * Y el periferico se reinicializo sin error.
 * Duracion total: unos 120 us como maximo (esperas de 5 a 10 us por paso), por lo que no pone en
 * riesgo el presupuesto de la etapa ni el watchdog.
 */
bool I2C_BusRecover(I2C_HandleTypeDef *hi2c)
{
    GPIO_InitTypeDef gi = {0};

    /* Apaga el I2C; esto tambien suelta los pines (HAL_I2C_MspDeInit) para poder usarlos como GPIO */
    HAL_I2C_DeInit(hi2c);

    /* Ambas lineas como salida open-drain con pull-up interno, igual que el bus I2C real */
    gi.Mode  = GPIO_MODE_OUTPUT_OD;
    gi.Pull  = GPIO_PULLUP;
    gi.Speed = GPIO_SPEED_FREQ_LOW;
    gi.Pin = I2C_SCL_PIN;  HAL_GPIO_Init(I2C_SCL_PORT, &gi);
    gi.Pin = I2C_SDA_PIN;  HAL_GPIO_Init(I2C_SDA_PORT, &gi);

    /* Ambas lineas sueltas (en alto) y una espera corta para que se estabilicen */
    SDA_HIGH();
    SCL_HIGH();
    Time_DelayUs(10);

    /* Hasta 9 pulsos de SCL: el esclavo termina de sacar el byte y suelta SDA */
    /* El lazo termina antes si SDA ya esta en alto. Medio periodo de 5 us da un reloj de unos 100 kHz */
    for (uint8_t i = 0; (i < 9U) && (SDA_READ() == GPIO_PIN_RESET); i++) {
        SCL_LOW();   Time_DelayUs(5);
        SCL_HIGH();  Time_DelayUs(5);
    }

    /* STOP: SDA sube mientras SCL esta alto */
    /* Se lleva SDA a bajo con SCL bajo, se sube SCL, y recien ahi se sube SDA: ese flanco es el STOP */
    SCL_LOW();   Time_DelayUs(5);
    SDA_LOW();   Time_DelayUs(5);
    SCL_HIGH();  Time_DelayUs(5);
    SDA_HIGH();  Time_DelayUs(5);

    /* Si SDA sigue en bajo despues de todo esto, el esclavo no suelta (falla de hardware o cable) */
    bool freed = (SDA_READ() == GPIO_PIN_SET);

    /* HAL_I2C_MspInit() devuelve los pines a su funcion alterna */
    HAL_StatusTypeDef st = HAL_I2C_Init(hi2c);

    return freed && (st == HAL_OK);
}

/*
 * Devuelve por puntero el nivel de cada linea (true = alto). Con el bus libre ambas deben estar en
 * alto por los pull-up. Cualquiera de los dos punteros puede ser NULL si ese dato no interesa.
 * La MEF la usa para distinguir "SDA colgada" (hace falta un reset) de "sensor que no contesta".
 */
void I2C_ReadLines(bool *scl_high, bool *sda_high)
{
    if (scl_high != NULL) *scl_high = (HAL_GPIO_ReadPin(I2C_SCL_PORT, I2C_SCL_PIN) == GPIO_PIN_SET);
    if (sda_high != NULL) *sda_high = (HAL_GPIO_ReadPin(I2C_SDA_PORT, I2C_SDA_PIN) == GPIO_PIN_SET);
}
