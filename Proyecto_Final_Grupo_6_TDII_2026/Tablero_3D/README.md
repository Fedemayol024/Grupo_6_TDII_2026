# Tablero del Datalogger — archivos 3D y de impresión

Todo lo que se usó para diseñar, ensamblar e imprimir el tablero del proyecto final **Datalogger y Control de Temperatura** (Grupo 6, Técnicas Digitales II, UTN FRT, 2026). Queda acá para que los próximos grupos puedan abrir el ensamble, reutilizar los modelos y ver cómo se resolvió el montaje.

![Vista general del ensamble](Imagenes/Ensamble_vista_general.png)

| Dato | Valor |
| :--- | :--- |
| Medidas del tablero | 380 × 238 mm, dos paneles unidos por marcos y trabas |
| Organización | 6 islas: A sensores, B registro y Bluetooth, C alimentación, D control (Nucleo), E interfaz, F ventilador |
| Fijación | 30 tornillos M2 × 12 roscados directo en el plástico, sin tuercas |
| Material | PLA, unos 420 g en total |
| Impresoras | 2 × Bambu Lab A1 en paralelo (una blanca, una negra y naranja) |
| Holguras | 0,3 mm en encastres; ranuras de letras de 1 mm, letras de 2 mm |
| Cableado | por debajo del tablero, sostenido con guías pegadas |

## Contenido

```
Tablero_3D/
├── Fusion_360/
│   └── Ensamble_Datalogger_G6.f3d     Ensamble completo (Fusion 360)
├── STEP/
│   ├── Modulos_y_componentes/         Placas y piezas comerciales (Nucleo, sensores, módulos…)
│   └── Piezas_del_tablero/            Piezas diseñadas por el grupo
├── Impresion_3D/
│   ├── Bambu_Studio/                  Placas listas para imprimir (.3mf)
│   ├── STL/                           Las mismas piezas sueltas, por impresora
│   └── Plantillas_de_prueba/          Plantillas para probar agujeros y encastres
├── Imagenes/                          Renders y mapa de las guías de cables
└── Prototipo_DIN_descartado/          Primera idea: carcasa para riel DIN (no se fabricó)
```

### Abrir el ensamble

- **Fusion 360:** *Archivo → Abrir → Abrir desde mi equipo* y elegir `Ensamble_Datalogger_G6.f3d`. El archivo trae adentro todos los componentes, así que no hace falta abrir los STEP por separado.
- **Otro programa (FreeCAD, SolidWorks, Onshape, Inventor):** usar los `.step` de la carpeta `STEP/`. Son el formato neutro y se abren en cualquier CAD.

## Piezas del tablero (diseño propio)

| Archivo | Qué es |
| :--- | :--- |
| `Panel_izquierdo.step`, `Panel_derecho.step` | Las dos mitades del tablero, con islas, agujeros M2 y ranuras para las letras |
| `Soporte_ventilador.step` | Soporte del ventilador de 80 mm inclinado a 45° |
| `Marco_izquierdo.step`, `Marco_derecho.step`, `Trabas_marcos.step` | Marcos que unen los dos paneles y sus trabas |
| `Guias_cables.step` | Guías que se pegan debajo del tablero para llevar los cables |
| `Accesorios_A_Sensores.step` … `Accesorios_E_Interfaz.step` | Tiras de pines, separadores y detalles de cada isla (solo para el ensamble) |
| `Cables.step` | El cableado modelado por debajo, por colores (solo para el ensamble) |

En `Modulos_y_componentes/` también hay tres modelos simplificados hechos por el grupo a partir de medidas con calibre: `Ventilador_80x80x25.step`, `Tornillo_M2x12.step` y `Placa_experimental_70x50.step`.

## Modelos de terceros y dónde descargarlos

> **Los links cambian con el tiempo.** Los sitios reorganizan sus páginas, los autores borran o renombran modelos y las URLs dejan de funcionar. Es muy probable que varios de estos links queden obsoletos; aun así sirven como referencia de **qué buscar**: el nombre del modelo, su autor y el sitio donde estaba publicado.

| Archivo en el repo | Componente | Fuente | Link de descarga (referencia) |
| :--- | :--- | :--- | :--- |
| `NUCLEO-F767ZI.step` | Placa Nucleo-144 | SnapMagic (SnapEDA) | https://www.snapeda.com/parts/NUCLEO-F767ZI/STMicroelectronics/view-part/ |
| `HC-05.step` | Módulo Bluetooth HC-05 (código ZC142200) | SnapMagic (SnapEDA) | https://www.snapeda.com/search/?q=ZC142200 |
| `KY-040.step` | Encoder rotativo KY-040 | GrabCAD | https://grabcad.com/library/ky-040-enkoder-s-tlacitkem-1 |
| `MicroSD.step` | Módulo lector de microSD | GrabCAD | https://grabcad.com/library/micro-sd-card-module-step-1 |
| `DS3231_HW-84.step` | Reloj de tiempo real DS3231 (placa HW-84) | GrabCAD | https://grabcad.com/library/hw-84-ds3231-real-time-clock-1 |
| `TFT_1.44.step` | Pantalla TFT de 1,44" | GrabCAD | https://grabcad.com/library/lcd-tft-1-44-1 |
| `XL4005.step` | Convertidor DC-DC (se usó como reemplazo del XL4016) | GrabCAD (fuente original no registrada) | Modelo de referencia del XL4016: https://grabcad.com/library/modulo-xl4016-1 |
| `BH1750.step` | Sensor de luz BH1750 (GY-30) | Librería usini (original de GrabCAD) | https://github.com/usini/usini_kicad_sensors |
| `BMP180.step` | Sensor de presión BMP180 (GY-68) | Librería usini | https://github.com/usini/usini_kicad_sensors |
| `Adafruit_HTU21D-F_1899.step` | Sensor HTU21D-F de Adafruit (producto 1899) | Generado desde el diseño de placa oficial de Adafruit, que no publica STEP | https://github.com/adafruit/Adafruit-HTU21D-Breakout-PCB |
| `Bornera_2p.step`, `Bornera_3p.step` | Borneras de 5,08 mm (Phoenix MKDS 1,5, equivalentes a KF301) | Librería 3D oficial de KiCad | https://gitlab.com/kicad/libraries/kicad-packages3D |

**Sobre la Nucleo:** el proyecto usa una **NUCLEO-F439ZI**, pero el modelo es el de la NUCLEO-F767ZI. Las dos usan la misma placa Nucleo-144 (MB1137), con las mismas medidas y agujeros. Las cotas se verificaron con el plano mecánico oficial de ST (manual UM1974) y con la plantilla de prueba impresa.

Los modelos de terceros pertenecen a sus autores y se incluyen solo como referencia académica, citando su fuente.

### Antes de descargar un STEP

- **Nunca descargues archivos STEP de sitios extraoficiales**, como foros, grupos de Telegram o carpetas compartidas de desconocidos. Pueden tener medidas equivocadas, estar modificados o venir dentro de comprimidos o ejecutables con malware.
- Buscá primero en la página del **fabricante** (ST, Adafruit…), después en **librerías oficiales** (KiCad) y en **plataformas reconocidas** (SnapMagic, GrabCAD, Ultra Librarian, 3D ContentCentral).
- Aunque el modelo venga de un sitio confiable, **superponé su footprint con el plano de la hoja de datos** y medí la placa real con calibre antes de diseñar alrededor de ella.

## Impresión 3D

![Vista final en blanco y negro](Imagenes/Vista_final_blanco_y_negro.png)

| Impresora | Archivo de Bambu Studio | Piezas |
| :--- | :--- | :--- |
| 1 — PLA blanco | `IMPRESORA_1_BLANCO.3mf` | Panel izquierdo, panel derecho, soporte del ventilador |
| 2 — PLA negro y naranja | `IMPRESORA_2_NEGRO_y_naranja.3mf` | Letras y logo (isologo UTN en naranja), marcos, trabas, guías para ranuras y guías de cables |

Los `.3mf` ya traen las piezas acomodadas en sus placas para la Bambu Lab A1. Si se usa otra impresora, abrir los `.stl` de `STL/` y armar las placas de nuevo.

### Plantillas de prueba

Conviene imprimirlas **antes** que el tablero: tardan minutos y evitan tirar una pieza grande.

| Archivo | Para qué sirve |
| :--- | :--- |
| `Plantilla_prueba_NUCLEO_F439ZI.stl` | Comprobar que los agujeros coinciden con la Nucleo y que el M2 rosca bien |
| `Plantilla_prueba_placa_70x50.stl` | Lo mismo para la placa experimental de 70 × 50 mm |
| `Prueba_de_encastre.stl` | Probar la holgura de 0,3 mm de las letras en sus ranuras |

## Cableado por debajo

![Cableado por debajo del tablero](Imagenes/Ensamble_cableado_abajo.png)

`Imagenes/Mapa_guias_vista_de_abajo.png` muestra dónde pegar cada una de las 20 guías de cables (`Guias_para_pegar_x20.stl`), visto desde abajo.

## Prototipo DIN descartado

La primera idea era un módulo para riel DIN, como un PLC: 9 módulos de 17,5 mm según DIN 43880 (157,5 × 90 × 70 mm) y traba para el riel de 35 mm de EN 60715. No se pudo fabricar: la placa propia de una sola capa dejaba siete puntos de masa aislados, no se consiguió quien hiciera doble faz a un precio razonable, y la placa de prototipos comprada como alternativa tardó casi un mes y no encajaba en la Nucleo (el conector CN7 queda corrido 1,02 mm respecto de la grilla de 2,54 mm). Por eso se pasó al tablero por islas. En `Prototipo_DIN_descartado/` quedan las tres piezas imprimibles (base, tapa y clip DIN), el plano de la vista explosionada y el informe de interferencias, como referencia.
