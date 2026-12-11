# BedrockReplay

Нативный C++20 мод записи, просмотра, кинематографического монтажа и экспорта повторов для **Minecraft Bedrock Edition (Android `arm64-v8a`)** под **LeviLauncher**.

## Возможности

- **Интерфейс в стиле Minecraft Bedrock** — чёткие пиксельные рамки, каменные 3D-панели Ore UI / Classic Stone, зелёные шкалы прогресса и полная русская локализация с автоподключением кириллического шрифта.
- **3D-пространственный голосовой чат (VoiceCraft 1.7.2 + кастомные эффекты)**:
  - Запись голосов каждого игрока отдельно с привязкой к тикам повтора (`.replayvoice`, сжатие IMA-ADPCM 4:1, 48 кГц) через локальный UDP-мост `127.0.0.1:24455`.
  - Сохраняются все эффекты голоса клиента VoiceCraft (`chipmunk`, `deep`, `robot`, `alien`, `radio`, питч и др.), а 3D-панорама, затухание по расстоянию, приглушение за стенами (3-лучевой raycast по блокам) и реверберация пересчитываются в реальном времени от позиции свободной или кинематографической камеры.
  - Воспроизведение через Android AAudio (`libaaudio.so`), импорт внешних `.wav`-дорожек с привязкой к любому игроку и экспорт в **MP4 с 3D-аудиодорожкой AAC (48 кГц, стерео)**.
- **Мультиверсионная архитектура**:
  - Многоуровневый поиск сигнатур (основные + гибкие ARM64 fallback-паттерны + RTTI vtable).
  - Внешние JSON-профили смещений и сигнатур (`resources/versions/profiles.json`, `config/versions/<версия>.json`, `config/versions/override.json`) для адаптации под новые версии Minecraft без пересборки.
  - Безопасная деградация второстепенных хуков и подробная диагностика в `config/bedrockreplay.log`.
- **Продвинутый редактор и экспорт**:
  - Свободная камера, переключение вида игроков (от 1-го и 3-го лица), ключевые кадры камеры и времени (Линейная, Плавная, Замедление, Удержание, Эрмит, Безье).
  - Прямой экспорт в MP4 (H.264 + AAC) в горизонтальном и вертикальном форматах (720p/1080p, 30/60 FPS).

## Требования

- Android-устройство `arm64-v8a` (Android 8.0+ для экспорта MP4).
- LeviLauncher с актуальным прелоадером.

## Установка

1. Соберите `BedrockReplay.levipack` (локально или через GitHub Actions).
2. Импортируйте `BedrockReplay.levipack` в менеджере модов LeviLauncher и включите его.
3. Запустите Minecraft через LeviLauncher — в главном меню появится кнопка **Повторы**.

## Команды в игре

| Команда | Описание |
|---|---|
| `/record start` | Начать или возобновить запись повтора (и 3D-голосов VoiceCraft) |
| `/record pause` | Поставить запись на паузу |
| `/record stop` | Остановить и сохранить повтор |

## Интеграция с VoiceCraft 1.7.2

Подробная инструкция по подключению моста UDP и формату пакетов находится в [docs/VOICECRAFT_INTEGRATION.md](docs/VOICECRAFT_INTEGRATION.md).
Готовый C#-мост для клиента/сервера VoiceCraft 1.7.2 находится в [integrations/voicecraft-1.7.2/ReplayVoiceBridge.cs](integrations/voicecraft-1.7.2/ReplayVoiceBridge.cs), а тестовый генератор UDP-потока — в [scripts/voicecraft_replay_bridge.mjs](scripts/voicecraft_replay_bridge.mjs).

## Сборка для Android (`arm64-v8a`)

Требуются: **Android NDK r28c**, **xmake**, **Python 3**.

```sh
xmake f -y -p android -a arm64-v8a -m release --ndk=/path/to/android-ndk-r28c
xmake -y
```

Готовые артефакты (`libBedrockReplay.so` и `BedrockReplay.levipack`) создаются в целевой директории `xmake` (`build/android/arm64-v8a/release/`).
