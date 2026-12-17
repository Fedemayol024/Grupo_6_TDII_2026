/**
 * @file uart_STM32.c
 * @author Mamani Flores Carlos (UTN FRT)
 * @brief Implementación del driver UART 100% no bloqueante con Ring Buffers RX/TX.
 * @details Contiene la gestión de colas circulares, secciones críticas seguras mediante PRIMASK
 *          y el despacho asíncrono integrado con la HAL de STM32.
 * @version 1.4
 * @date 2026
 */

#include "uart_STM32.h"

/* ============================================================================
 * CONFIGURACIONES Y CONSTANTES PRIVADAS
 * ============================================================================ */

/*
 * Tamaño fijo para los buffers circulares de recepción y transmisión (en bytes).
 * DEBE ser potencia de 2: el avance circular se resuelve con una máscara de bits.
 * Capacidad útil = UART_BUFFER_SIZE - 1 (una posición se sacrifica para distinguir
 * "lleno" de "vacío").
 */
#define UART_BUFFER_SIZE 512

/* Verificación en tiempo de compilación de la restricción anterior */
_Static_assert((UART_BUFFER_SIZE & (UART_BUFFER_SIZE - 1)) == 0,
               "UART_BUFFER_SIZE debe ser potencia de 2");

/* Máscara para el avance circular de índices (equivale a % UART_BUFFER_SIZE) */
#define UART_INDEX_MASK (UART_BUFFER_SIZE - 1)

/*
 * Estructura de control para un Ring Buffer (FIFO circular).
 * Utiliza índices head (escritura) y tail (lectura) declarados como volatile
 * para garantizar la consistencia entre el bucle principal y las interrupciones (ISR).
 *   - Buffer vacío: head == tail
 *   - Buffer lleno: ((head + 1) & MASK) == tail
 */
typedef struct {
    uint8_t buffer[UART_BUFFER_SIZE];
    volatile uint16_t head;
    volatile uint16_t tail;
} RingBuffer_t;

/* ============================================================================
 * VARIABLES PRIVADAS DEL DRIVER
 * ============================================================================ */
static UART_HandleTypeDef *uart_instance = NULL;  /* Puntero a la instancia UART de la HAL */
static uint8_t rx_byte = 0;                       /* Variable de un solo byte para la escucha asíncrona RX */
static uint8_t tx_byte = 0;                       /* Byte actual en vuelo transmitido por interrupción */
static volatile uint8_t is_tx_busy = 0;           /* Bandera de estado: indica si el transmisor está activo */
static volatile uint8_t rx_needs_rearm = 0;       /* Indica que falló el re-arm de RX y hay que reintentar */

/* Contadores de diagnóstico */
static volatile uint32_t rx_overflow_count = 0;   /* Bytes recibidos perdidos por buffer RX lleno */
static volatile uint32_t tx_overflow_count = 0;   /* Bytes descartados por buffer TX lleno */
static volatile uint32_t rx_rearm_fail_count = 0; /* Fallos de HAL_UART_Receive_IT al re-armar */

/* Instancias independientes de los Ring Buffers para recepción y transmisión */
static RingBuffer_t rx_ring_buffer = { .head = 0, .tail = 0 };
static RingBuffer_t tx_ring_buffer = { .head = 0, .tail = 0 };

/* ============================================================================
 * SECCIONES CRÍTICAS SEGURAS (MANEJO DE PRIMASK)
 * ============================================================================
 * Almacenan el estado previo del registro PRIMASK y deshabilitan interrupciones.
 * Permiten llamadas anidadas seguras al restaurar exactamente el estado anterior.
 *
 * ATENCIÓN: UART_ENTER_CRITICAL() DECLARA la variable local _primask, por lo que
 * solo puede usarse UNA vez por scope y debe emparejarse con UART_EXIT_CRITICAL().
 */
#define UART_ENTER_CRITICAL()  uint32_t _primask = __get_PRIMASK(); __disable_irq()
#define UART_EXIT_CRITICAL()   __set_PRIMASK(_primask)

/* ============================================================================
 * FUNCIONES AUXILIARES PRIVADAS
 * ============================================================================ */

/*
 * Re-arma la recepción de 1 byte por interrupción.
 * Si la HAL lo rechaza, cuenta el fallo y deja rx_needs_rearm activo para que
 * UART_Driver_Process() lo reintente desde el main (la recepción no se corta en silencio).
 */
static void rx_rearm(void) {
    if (HAL_UART_Receive_IT(uart_instance, &rx_byte, 1) == HAL_OK) {
        rx_needs_rearm = 0;
    } else {
        rx_needs_rearm = 1;
        rx_rearm_fail_count++;
    }
}

/*
 * Gestiona y despacha el envío del próximo byte disponible en el Ring Buffer TX.
 * IMPORTANTE: Debe ejecutarse estrictamente con interrupciones deshabilitadas
 * para proteger la integridad de los punteros del buffer.
 * Lógica defensiva: si la HAL rechaza el envío, restituye el índice y libera el flag
 * (el byte se reintenta en el próximo SendChar o en UART_Driver_Process()).
 */
static void tx_kick(void) {
    /* Si los punteros head y tail coinciden, el buffer está vacío */
    if (tx_ring_buffer.head == tx_ring_buffer.tail) {
        is_tx_busy = 0;
        return;
    }

    /* Extraemos el siguiente byte del buffer circular (FIFO) */
    tx_byte = tx_ring_buffer.buffer[tx_ring_buffer.tail];
    tx_ring_buffer.tail = (tx_ring_buffer.tail + 1) & UART_INDEX_MASK;

    /* Intentamos disparar la transmisión por interrupción con la HAL */
    if (HAL_UART_Transmit_IT(uart_instance, &tx_byte, 1) == HAL_OK) {
        is_tx_busy = 1;
    } else {
        /* Si la HAL falla, devolvemos el byte al buffer (retrocedemos el tail) y liberamos el flag */
        tx_ring_buffer.tail = (tx_ring_buffer.tail - 1) & UART_INDEX_MASK;
        is_tx_busy = 0;
    }
}

/* ============================================================================
 * FUNCIONES PÚBLICAS DEL DRIVER
 * ============================================================================ */

/* Inicializa el driver: engancha la instancia HAL y reinicia buffers, banderas y contadores */
void UART_Driver_Init(UART_HandleTypeDef *huart) {
    uart_instance = huart;

    /* Reiniciamos los índices de ambos buffers a cero */
    rx_ring_buffer.head = 0;
    rx_ring_buffer.tail = 0;
    tx_ring_buffer.head = 0;
    tx_ring_buffer.tail = 0;

    is_tx_busy = 0;
    rx_needs_rearm = 0;
    rx_overflow_count = 0;
    tx_overflow_count = 0;
    rx_rearm_fail_count = 0;
}

/* Encola un carácter en el buffer TX y arranca la transmisión si estaba detenida.
 * Devuelve 1 si lo encoló, 0 si lo descartó (buffer lleno o driver sin inicializar). */
uint8_t UART_Driver_SendChar(char c) {
    if (uart_instance == NULL) return 0;

    uint8_t queued = 0;

    /* Protegemos la sección crítica al manipular el ring buffer TX desde el main */
    UART_ENTER_CRITICAL();

    /* Calculamos la siguiente posición del head de forma circular */
    uint16_t next_head = (tx_ring_buffer.head + 1) & UART_INDEX_MASK;

    /* Verificamos que el buffer no esté lleno (evitamos colisión con el tail) */
    if (next_head != tx_ring_buffer.tail) {
        tx_ring_buffer.buffer[tx_ring_buffer.head] = (uint8_t)c;
        tx_ring_buffer.head = next_head;
        queued = 1;
    } else {
        /* Buffer lleno: el carácter se descarta para evitar bloqueos */
        tx_overflow_count++;
    }

    /* Si el transmisor hardware no está ocupado, arrancamos el proceso de envío */
    if (!is_tx_busy) {
        tx_kick();
    }

    UART_EXIT_CRITICAL();

    return queued;
}

/* Encola una cadena terminada en nulo carácter por carácter.
 * Devuelve la cantidad de caracteres encolados; corta al primer carácter que no entra. */
uint16_t UART_Driver_SendString(const char *str) {
    uint16_t count = 0;

    if (str == NULL) return 0;

    while (*str != '\0') {
        if (!UART_Driver_SendChar(*str)) {
            break;  /* Buffer lleno: cortamos para no enviar texto fragmentado */
        }
        count++;
        str++;
    }

    return count;
}

/* Abre la escucha asíncrona por interrupción (llamar después de UART_Driver_Init) */
void UART_Driver_StartReceive_IT(void) {
    if (uart_instance != NULL) {
        rx_rearm();
    }
}

/* Devuelve 1 si hay datos nuevos en el buffer RX (head != tail) */
uint8_t UART_Driver_DataAvailable(void) {
    return (rx_ring_buffer.head != rx_ring_buffer.tail);
}

/* Extrae el byte más antiguo del buffer RX (FIFO). Devuelve 1 si leyó, 0 si no había datos */
uint8_t UART_Driver_ReadChar(uint8_t *pData) {
    if (pData == NULL || !UART_Driver_DataAvailable()) {
        return 0;  /* No hay datos para leer */
    }

    /* Extraemos el byte desde la cola del buffer RX */
    *pData = rx_ring_buffer.buffer[rx_ring_buffer.tail];

    /* Barrera de memoria: el dato debe leerse ANTES de liberar el slot avanzando el tail,
     * porque la ISR podría reutilizar esa posición inmediatamente. */
    __DMB();

    rx_ring_buffer.tail = (rx_ring_buffer.tail + 1) & UART_INDEX_MASK;

    return 1;  /* Lectura exitosa */
}

/* Tarea de mantenimiento: llamar periódicamente desde el bucle principal.
 * Reintenta el re-arm de RX si falló y reactiva el TX si quedó trabado. */
void UART_Driver_Process(void) {
    if (uart_instance == NULL) return;

    UART_ENTER_CRITICAL();

    /* Reintento de re-arm de RX si falló antes y la HAL ya está libre */
    if (rx_needs_rearm && uart_instance->RxState == HAL_UART_STATE_READY) {
        rx_rearm();
    }

    /* Recuperación de TX: la HAL está libre pero el driver tiene trabajo pendiente
     * (flag colgado o datos en el buffer con el transmisor detenido) */
    if (uart_instance->gState == HAL_UART_STATE_READY) {
        if (is_tx_busy || (tx_ring_buffer.head != tx_ring_buffer.tail)) {
            tx_kick();
        }
    }

    UART_EXIT_CRITICAL();
}

/* Getters de diagnóstico */
uint32_t UART_Driver_GetRxOverflowCount(void)  { return rx_overflow_count; }
uint32_t UART_Driver_GetTxOverflowCount(void)  { return tx_overflow_count; }
uint32_t UART_Driver_GetRxRearmFailCount(void) { return rx_rearm_fail_count; }

/* Manejador de recepción completada (llamar desde HAL_UART_RxCpltCallback).
 * Guarda el byte recibido en el buffer RX y re-arma la escucha. */
void UART_Driver_RxHandler(UART_HandleTypeDef *huart) {
    /* Ignoramos callbacks de otras UART del proyecto */
    if (uart_instance == NULL || huart != uart_instance) return;

    /* Calculamos la siguiente posición para almacenar el byte recibido */
    uint16_t next_head = (rx_ring_buffer.head + 1) & UART_INDEX_MASK;

    /* Si el buffer RX no está lleno, guardamos el byte recibido */
    if (next_head != rx_ring_buffer.tail) {
        rx_ring_buffer.buffer[rx_ring_buffer.head] = rx_byte;
        rx_ring_buffer.head = next_head;
    } else {
        /* Buffer RX lleno: el byte se pierde */
        rx_overflow_count++;
    }

    /* Reiniciamos inmediatamente la escucha para el siguiente byte entrante */
    rx_rearm();
}

/* Manejador de transmisión completada (llamar desde HAL_UART_TxCpltCallback).
 * Despacha el siguiente byte del buffer TX o libera is_tx_busy si se vació. */
void UART_Driver_TxHandler(UART_HandleTypeDef *huart) {
    /* Ignoramos callbacks de otras UART del proyecto */
    if (uart_instance == NULL || huart != uart_instance) return;

    /* Protegemos la sección crítica al despachar el siguiente byte desde la ISR */
    UART_ENTER_CRITICAL();
    tx_kick();
    UART_EXIT_CRITICAL();
}

/* Manejador de errores UART (llamar desde HAL_UART_ErrorCallback).
 * Re-arma RX si corresponde y destraba TX si la HAL ya lo liberó. */
void UART_Driver_ErrorHandler(UART_HandleTypeDef *huart) {
    /* Ignoramos callbacks de otras UART del proyecto */
    if (uart_instance == NULL || huart != uart_instance) return;

    /*
     * Nota: La HAL de ST limpia automáticamente los flags de error (ORE, NE, FE, PE)
     * antes de invocar este callback.
     *  - Tras ORE la HAL aborta la recepción y deja RxState en READY: hay que re-armar.
     *  - Tras FE/NE/PE la recepción sigue en BUSY_RX: re-armar devolvería HAL_BUSY.
     */
    if (uart_instance->RxState == HAL_UART_STATE_READY) {
        rx_rearm();
    }

    /* Si la HAL ya liberó el TX pero el driver sigue marcándolo ocupado, lo destrabamos */
    UART_ENTER_CRITICAL();
    if (is_tx_busy && uart_instance->gState == HAL_UART_STATE_READY) {
        tx_kick();
    }
    UART_EXIT_CRITICAL();
}
