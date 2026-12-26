# Contribuir a P4AU-CrossPlatform

¡Gracias por querer ayudar! Se aceptan reportes de bugs, fallos del online, ideas de mejora y pull requests para
Linux, Windows y Android.

## Antes de abrir un issue

1. Comprueba que estás usando la última versión de `main` o de la release disponible.
2. Mira si ya existe un issue parecido para no duplicarlo.
3. Prepara los datos del apartado siguiente: sin pasos y logs es muy difícil reproducir el fallo.

Los issues se abren en:
https://github.com/Israjdk/P4AU-CrossPlatform/issues

Novedades, actualizaciones, tutoriales y vídeos de cómo funciona el proyecto en el canal de YouTube:
https://www.youtube.com/@P4AUCROSSPLATFORM

Para dudas rápidas, partidas, pruebas o hablar con la comunidad, también puedes entrar al Discord:
https://discord.gg/W3YZJttT

## Cómo reportar un bug o fallo

Incluye en el issue:

- **Plataforma:** Linux, Windows o Android.
- **Versión:** commit/release, y en Android versión de Android + modelo del teléfono/GPU; en PC versión del
  sistema y GPU/driver.
- **Dónde ocurre:** launcher, compilación, juego offline, sala, combate clasificatorio, clasificación, cuentas,
  servidor dedicado, etc.
- **Pasos para reproducirlo:** qué hiciste y en qué orden, indicando si usabas mando o controles táctiles.
- **Resultado esperado y resultado real:** qué pasó y qué error/captura apareció.
- **Logs:**
  - PC: `private/p4au/nx.log` y, si aplica, `private/p4au/launcher_install.log`.
  - Android: `nx.log` en `Almacenamiento interno/Persona 4 Arena Ultimax/` (o Exportar registros desde el
    launcher).
  - Servidor: `private/p4au/dedicated_server.log` (si el fallo es del online). Puedes filtrar por
    `UNHANDLED`, `handler error` o la hora del fallo.
- **Capturas o vídeo** si el fallo es visual o de la interfaz.

> [!IMPORTANT]
> **Nunca adjuntes ROMs, `.nsp`/`.xci`, `prod.keys`, `title.keys`, partidas guardadas ni el contenido de
> `private/`.** Tampoco publiques contraseñas, tokens de sesión ni datos personales en issues o logs. Si un log
> contiene algo sensible, bórralo o redáctalo antes de subirlo.

## Ideas y mejoras

Para proponer una función nueva o un cambio de comportamiento, abre un issue explicando:

- el problema o necesidad que resuelve,
- en qué plataforma(s) aplica,
- cómo te imaginas el uso,
- si es una mejora del online, del launcher, de controles o de compilación.

## Pull requests

- Crea una rama desde `main` y haz el cambio ahí.
- Mantén el estilo del código existente y los cambios centrados en un tema.
- Si cambias el comportamiento del online, añade o actualiza tests en `tests/` y ejecuta:
  ```bash
  private/venv/bin/python -m unittest discover -s tests -v
  ```
- Si tocas el runtime o el recompilador, compila en la plataforma afectada y ejecuta los tests C++ cuando aplique:
  ```bash
  cmake --build private/p4au/build
  ctest --test-dir private/p4au/build --output-on-failure
  ```
- Si el cambio afecta a Linux, Windows y/o Android, indícalo en la descripción del PR y prueba las plataformas que
  tengas disponibles.
- **No subas nunca** `private/`, `build/`, `nvn_shaders.s`, ROMs, claves, firmware, datos derivados del dump ni
  credenciales.
- Al enviar una contribución aceptas que se publique bajo la licencia **MIT** del proyecto, respetando los créditos
  del autor original ([Brandon04Gonzalez / p4au-android](https://github.com/Brandon04Gonzalez/p4au-android)) y del
  runtime ([BelmanteGu / SwitchGamesRecomp](https://github.com/BelmanteGu/SuperMarioWonderRecomp)).
