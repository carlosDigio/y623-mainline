# y623-mainline (fork)

[English](README.md) | **Español**

Linux mainline y un sistema mínimo, sin binarios del fabricante, para la cámara
**Yi 2K Pro (modelo Y623, Allwinner V831, 64 MiB de RAM)**. Arranca desde la
tarjeta SD y no modifica la memoria flash de la cámara.

Es un fork de [k0tletki/y623-mainline](https://github.com/k0tletki/y623-mainline),
que hizo la parte difícil: el port del kernel, los drivers, los servidores RTSP
y ONVIF y el detector en la NPU. Este fork lo convierte en una cámara de
vigilancia desatendida, que funciona detrás de un router móvil y se gestiona
desde Home Assistant, sin nube.

## Qué aporta este fork

| Área | Original | Este fork |
|---|---|---|
| Acceso remoto | Red local | Túnel **WireGuard** opcional en el kernel. Conecta la cámara hacia fuera, así que funciona detrás de CGNAT (4G/5G) |
| Grabación | No tiene | **Grabación circular** en la tarjeta SD con sonido; se borra primero lo más antiguo. Continua o solo mientras hay una persona |
| Gestión | `camera.conf` y SSH | **API HTTP** (`y623d`) con clave: estado, ajustes, grabaciones y reinicio |
| Home Assistant | RTSP/ONVIF genérico | API pensada para una **integración propia** (ver más abajo) |
| Privacidad | No tiene | **Modo privacidad**: sin captura, codificador, micrófono, detector, grabación ni luz IR |
| Avisos de persona | Una petición HTTP | **Reintentos** durante 5 minutos como máximo, en un hilo aparte: un corte no pierde el aviso |
| Teléfonos conocidos | No tiene | Indica si hasta 10 teléfonos de una lista están en el Wi-Fi de la cámara, para **no avisar** cuando llega alguien de casa |
| Fecha y hora | No tiene | Impresas en el vídeo principal y en las grabaciones |
| Corrección de lente | Se fija en `camera.conf` | Ajuste que se cambia en marcha; **apagada por defecto** para ahorrar RAM |
| Red | DHCP se rinde | Reintentos de DHCP sin límite, supervisión del Wi-Fi y del túnel, ahorro de energía realmente desactivado |
| Detector | Personas y gatos | **Solo personas** |

### WireGuard

Un único `wg0.conf` con la sintaxis de wg-quick. El nombre del servidor se
vuelve a resolver cuando se pierde la conexión, así que admite DNS dinámico.
Ver [docs/wireguard.md](docs/wireguard.md) (en inglés).

### Grabación

Ficheros MPEG-TS en una segunda partición dedicada. Está desactivada hasta que
se crea el fichero `ENABLE.REC`, y el firmware nunca particiona ni formatea una
tarjeta. Sigue grabando sin red. Ver [docs/recording.md](docs/recording.md) (en inglés).

### API de gestión

`y623d` escucha en el puerto 8623 solo si hay una clave instalada. Informa de la
salud, la memoria, el Wi-Fi, WireGuard, el vídeo, el detector y la tarjeta, y
cambia en marcha estos ajustes: privacidad, detector, modo de grabación,
micrófono y ganancia, LED, modo noche, fps, calidad, corrección de lente y
umbrales del detector. Es HTTP sin cifrar: úsala en casa o por WireGuard y nunca
abras el puerto en el router. Ver [docs/management-api.md](docs/management-api.md) (en inglés).

### Home Assistant

Una integración propia, basada en esta API, ofrece la cámara, sensores,
interruptores, modos (privacidad, normal, vigilancia y silenciosa), avisos de
persona con foto, teléfonos conocidos y las grabaciones en el navegador de
medios. Está en un repositorio aparte que **todavía no es público**. Mientras
tanto, la API está documentada y el vídeo RTSP funciona con las integraciones de
cámara estándar de Home Assistant.

### Teléfonos conocidos

La cámara envía peticiones ARP y solo cuenta el teléfono que responde, así que
una entrada antigua nunca pasa por alguien que está allí. El router debe permitir
que los clientes Wi-Fi se vean entre sí. Evita falsas alarmas, pero no es un
control de acceso: una dirección se puede copiar.

## Heredado del original

- Linux 7.3.4 con drivers para los controladores de reloj y pines del V831, el
  sensor GC3003, la captura VIN/ISP, el codificador H.264 (cedrus-enc), el motor
  de corrección de lente EISE, la NPU y el códec de audio. El Wi-Fi RTL8189FS
  usa el driver externo.
- **camrtsp**: servidor RTSP con H.264 de 1920x1080 a 30 fps (`/main`) y un flujo
  secundario de 640x360 (`/sub`), con audio L16/G.711 y corrección de ojo de pez
  por hardware. Controla también la exposición, el balance de blancos y el modo
  día/noche con los LED infrarrojos. La latencia es de unos 0,2 s.
- **onvifd**: ONVIF Profile S (descubrimiento, vídeo, imagen y eventos PullPoint).
- **persond**: detección de personas con YOLOv5n en la NPU, a unos 50 ms por
  fotograma. Informa por eventos ONVIF, peticiones HTTP y `/tmp/person.state`.
- **Sistema**: binarios estáticos con musl de busybox, wpa_supplicant (WPA2-PSK)
  y dropbear (SSH solo con clave).

No se usan ni se distribuyen binarios del fabricante. Lo único tomado del
firmware original son las matrices de color del GC3003 (ver el aviso en
`kernel/patches/0008-*`).

## Límites

- La RAM va justa: unos 11 MB disponibles con la corrección de lente apagada y
  5-6 MB con ella encendida.
- La grabación por evento no guarda los segundos previos: empieza al detectar a
  la persona.
- Las grabaciones no están cifradas, y las claves guardadas en la tarjeta tampoco.
- Los ajustes, incluido el modo privacidad, solo sobreviven a un reinicio si la
  tarjeta tiene la grabación activada.
- La hora impresa usa por defecto la zona horaria de España peninsular.

## Estructura

| Ruta | Contenido | Licencia |
|---|---|---|
| `kernel/` | parches sobre linux-7.3.4 (+ Cedrus de Bootlin) | GPL-2.0 (DT: GPL-2.0+ OR MIT) |
| `u-boot/` | parche sobre U-Boot de OpenIPC: arranque desde SD | GPL-2.0+ |
| `userspace/` | camrtsp, onvifd, persond + NPU, y623d y utilidades | 0BSD, salvo los ficheros marcados GPL-2.0 |
| `tools/` | pruebas y preparación del Wi-Fi | 0BSD |
| `ml/` | compilador de YOLOv5n para la NPU y datos de calibración | 0BSD |
| `rootfs/` | init, scripts y `camera.conf` | 0BSD |
| `configs/` | configuración de busybox, wpa_supplicant y dropbear | 0BSD |
| `upstream.lock` | fuentes de terceros, fijadas por revisión o hash | - |

El código de terceros se descarga al compilar y no forma parte del repositorio.
Si distribuyes una imagen, ten en cuenta que persond incluye código de NVDLA de
NVIDIA (BSD-3-Clause, conserva su aviso) y que los pesos de YOLOv5n y el `.nnp`
compilado a partir de ellos son AGPL-3.0 (Ultralytics).

## Compilación

    nix build                     # ficheros de la tarjeta SD sin claves + U-Boot
    nix run .#sd-image -- secrets/ sd.img            # imagen completa de 64 MiB
    nix run .#sd-image -- --files secrets/ boot/     # solo los ficheros FAT, para una tarjeta existente
    nix develop                   # herramientas para trabajar con el código

Las claves nunca van al repositorio ni al almacén de Nix. `sd-image` las lee de
una carpeta ignorada por Git:

- `wpa_supplicant.conf` (ver `rootfs/etc/wpa_supplicant.conf.example`)
- `authorized_keys`
- `dropbear_ed25519_host_key` (se genera la primera vez si falta)
- `wg0.conf` (opcional, túnel WireGuard)
- `y623d.token` (opcional, activa la API de gestión)

Los pasos manuales están en [docs/building.md](docs/building.md) (en inglés).

## Pruebas

En un ordenador con compilador de C, Python 3, curl y FFmpeg:

    sh tools/test-y623d.sh     # API de gestión
    sh tools/test-record.sh    # grabador
    sh tools/test-hook.sh      # reintentos de avisos

## Estado

Proyecto personal, sin soporte y sin la calidad necesaria para integrarse en el
kernel oficial. Úsalo bajo tu responsabilidad (ver LICENSE).

La versión 5.9.4 del firmware funciona en una cámara real, pero esa imagen se
montó con otros scripts: la compilación con Nix **no se ha probado** con lo que
añade este fork.
