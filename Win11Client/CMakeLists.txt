cmake_minimum_required(VERSION 3.21)
# RC — ради resources/app.rc: значок .exe (панель задач, Alt+Tab, ярлык).
# Без него CMake не знает, чем собирать .rc, и молча его пропустит.
# C — ради third_party/rnnoise: шумоподавление написано на чистом C.
project(Win11Client VERSION 1.16 LANGUAGES C CXX RC)

# ---- MeetUp Win11 client ----------------------------------------------------
# Qt6/QML desktop client for the MeetUp conference server.
# Milestone M0: themed UI shell on mock data (no networking/media yet).
# See docs/ROADMAP.md for the full plan.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

# MultimediaPrivate — отдельный компонент: цель Qt6::MultimediaPrivate сама по
# себе не появляется от Multimedia, её нужно запросить явно (см. ScreenSources).
# GuiPrivate — ради HMONITOR экрана: публичного способа узнать, какому монитору
# Windows соответствует QScreen, нет вовсе (см. src/ScreenSources.cpp).
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui GuiPrivate Qml Quick QuickControls2
                                         Network WebSockets Multimedia MultimediaPrivate)

find_package(Opus CONFIG REQUIRED)

# FFmpeg: Find-модуль vcpkg должен победить одноимённый модуль самого Qt.
# Qt кладёт свой каталог модулей в CMAKE_MODULE_PATH при find_package(Qt6)
# выше, а его FindFFMPEG.cmake требует avformat, который мы осознанно не
# собираем, — и оставляет FFMPEG_LIBRARIES без swscale (LNK2019 на sws_*).
list(PREPEND CMAKE_MODULE_PATH "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/ffmpeg")
find_package(FFMPEG REQUIRED)   # наполняет переменные FFMPEG_*

# SpeexDSP: эхоподавитель микрофона (см. src/media/EchoCanceller.h). Порт vcpkg
# отдаёт только заголовки и библиотеку, без CMake-конфига, поэтому ищем их
# руками; тулчейн vcpkg сам подставляет свои каталоги в пути поиска (и
# debug/lib — для Debug). DLL (libspeexdsp.dll) он же кладёт рядом с exe.
find_path(SPEEXDSP_INCLUDE_DIR speex/speex_echo.h REQUIRED)
find_library(SPEEXDSP_LIBRARY NAMES speexdsp libspeexdsp REQUIRED)

qt_standard_project_setup(REQUIRES 6.5)

# ---- RNNoise: шумоподавление микрофона -------------------------------------
# Вендорится, а не тянется из vcpkg: порт rnnoise там есть, но собран под
# autotools и в своих платформах Windows не заявляет вовсе. Зависимостей у
# библиотеки при этом нет ни одной — это чистый C, поэтому вендоринг здесь
# стоит дешевле, чем свой порт.
#
# Источник: github.com/xiph/rnnoise @ 70f1d256 (2025-02-22).
# Веса (src/rnnoise_data.c) в репозитории апстрима НЕ лежат — их качает
# download_model.sh по хэшу из model_version. Файл положен сюда уже скачанным:
# без него сборка не поднимется, а требовать sh-скрипт на Windows незачем.
set(RNNOISE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/rnnoise)
add_library(rnnoise STATIC
    ${RNNOISE_DIR}/src/denoise.c
    ${RNNOISE_DIR}/src/rnn.c
    ${RNNOISE_DIR}/src/pitch.c
    ${RNNOISE_DIR}/src/kiss_fft.c
    ${RNNOISE_DIR}/src/celt_lpc.c
    ${RNNOISE_DIR}/src/nnet.c
    ${RNNOISE_DIR}/src/nnet_default.c
    ${RNNOISE_DIR}/src/parse_lpcnet_weights.c
    ${RNNOISE_DIR}/src/rnnoise_data.c
    ${RNNOISE_DIR}/src/rnnoise_tables.c
)
target_include_directories(rnnoise PUBLIC ${RNNOISE_DIR}/include)
target_include_directories(rnnoise PRIVATE ${RNNOISE_DIR}/src)
# CMAKE_AUTOMOC включён глобально и цепляется к каждой цели. Здесь чистый C
# без единого Q_OBJECT, а один только файл весов — 74 МБ: пусть moc его не
# читает.
set_target_properties(rnnoise PROPERTIES AUTOMOC OFF)

# Векторизация выбирается на старте по фактическому процессору (RTCD), а не
# флагом сборки: собранный с /arch:AVX2 целиком бинарник просто не запустится
# там, где AVX2 нет. Замерено на 60 с звука: без SIMD 0.47 мс на кадр 10 мс,
# с диспетчером — 0.27 мс, то есть почти вдвое.
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_sources(rnnoise PRIVATE
        ${RNNOISE_DIR}/src/x86/x86_dnn_map.c
        ${RNNOISE_DIR}/src/x86/x86cpu.c
        ${RNNOISE_DIR}/src/x86/nnet_sse4_1.c
        ${RNNOISE_DIR}/src/x86/nnet_avx2.c
    )
    target_compile_definitions(rnnoise PRIVATE RNN_ENABLE_X86_RTCD)
    # У MSVC нет ключа «включить SSE4.1»: на x64 эти интринсики доступны всегда,
    # а вот __SSE4_1__ компилятор сам не определяет — за него это делает
    # x86_arch_macros.h, но только увидев OPUS_X86_MAY_HAVE_SSE4_1.
    set_source_files_properties(${RNNOISE_DIR}/src/x86/nnet_sse4_1.c PROPERTIES
        COMPILE_DEFINITIONS OPUS_X86_MAY_HAVE_SSE4_1)
    # А вот AVX2 — ровно наоборот: нужен ключ, и строго на этот один файл.
    if(MSVC)
        set_source_files_properties(${RNNOISE_DIR}/src/x86/nnet_avx2.c PROPERTIES
            COMPILE_OPTIONS /arch:AVX2)
    else()
        set_source_files_properties(${RNNOISE_DIR}/src/x86/nnet_avx2.c PROPERTIES
            COMPILE_OPTIONS "-mavx2;-mfma")
    endif()
endif()

# ---- Ferry: передача файлов в чате -----------------------------------------
# Ядро Ferry (github.com/vi5vi5vi5/Ferry): чанки, манифест, ссылка, BLAKE3,
# JSON — тот же код, что у его CLI и релея, без копий. Качает
# scripts/fetch-deps.ps1 по прибитому коммиту; FERRY_DIR можно направить на
# свой checkout Ferry, чтобы править оба проекта разом.
#
# Шифрование Ferry держит отдельной целью на OpenSSL (ferry-crypto) — её мы НЕ
# собираем: тот же core/Crypto.h реализован на CNG (src/ferry/FerryCrypto.cpp),
# как и сквозное шифрование конференции, и OpenSSL в дистрибутив не едет.
# EXCLUDE_FROM_ALL ровно поэтому: из каталога ядра собирается только то, на что
# сошлются цели ниже.
set(FERRY_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ferry CACHE PATH
    "Ferry source tree (core/, Cli/) - fetched by scripts/fetch-deps.ps1")
add_subdirectory(${FERRY_DIR}/core ${CMAKE_CURRENT_BINARY_DIR}/ferry EXCLUDE_FROM_ALL)
# Ferry пишется на C++20 (так его собирают CLI и релей); заголовки ядра при
# этом обходятся C++17, и код клиента их включает как есть.
set_target_properties(ferry-core PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
# Исходники Ferry — UTF-8 без BOM. Без /utf-8 русская MSVC читает их как
# cp1251, и строки с кириллицей (пароль, тестовые векторы) едут мимо.
if(MSVC)
    target_compile_options(ferry-core PRIVATE /utf-8)
endif()

# Argon2id для раздач по паролю — эталонная реализация из CLI Ferry, без
# потоков (как у него самого): параметры протокола фиксированы, p = 1.
set(FERRY_ARGON2_DIR ${FERRY_DIR}/Cli/third_party/argon2)
add_library(ferry-argon2 STATIC
    ${FERRY_ARGON2_DIR}/src/argon2.c
    ${FERRY_ARGON2_DIR}/src/core.c
    ${FERRY_ARGON2_DIR}/src/encoding.c
    ${FERRY_ARGON2_DIR}/src/ref.c
    ${FERRY_ARGON2_DIR}/src/blake2/blake2b.c
)
target_include_directories(ferry-argon2 PUBLIC ${FERRY_ARGON2_DIR}/include)
target_compile_definitions(ferry-argon2 PRIVATE ARGON2_NO_THREADS)
set_target_properties(ferry-argon2 PROPERTIES AUTOMOC OFF)

# Всё, что клиенту нужно от Ferry сверх ядра: шифрование на CNG и пароль
# (выравнивание фразы — Cli/Password.cpp как есть, расходиться с браузером
# и CLI ему нельзя ни на байт).
add_library(ferry-cng STATIC
    src/ferry/FerryCrypto.cpp
    ${FERRY_DIR}/Cli/Password.cpp
)
target_link_libraries(ferry-cng PUBLIC ferry-core ferry-argon2 bcrypt)
set_target_properties(ferry-cng PROPERTIES AUTOMOC OFF CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
if(MSVC)
    target_compile_options(ferry-cng PRIVATE /utf-8)
endif()

# Проверки шифрования на CNG — вне обычной сборки, по требованию:
#   cmake --build out/build/release --target ferry-core-test ferry-cng-test
# ferry-core-test — самотесты ядра Ferry как есть, но против нашего
# FerryCrypto.cpp вместо OpenSSL; ferry-cng-test — ответы, снятые с OpenSSL.
add_executable(ferry-core-test EXCLUDE_FROM_ALL ${FERRY_DIR}/tests/CoreTests.cpp)
target_link_libraries(ferry-core-test PRIVATE ferry-cng)
target_compile_definitions(ferry-core-test PRIVATE FERRY_TEST_PASSWORD)
add_executable(ferry-cng-test EXCLUDE_FROM_ALL tests/FerryCngTest.cpp)
target_link_libraries(ferry-cng-test PRIVATE ferry-cng)
foreach(t ferry-core-test ferry-cng-test)
    set_target_properties(${t} PROPERTIES AUTOMOC OFF CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    if(MSVC)
        target_compile_options(${t} PRIVATE /utf-8)
    endif()
endforeach()

# Стенд приёма без интерфейса: тот же движок, что у карточки в чате, — для
# проверки против настоящего релея и CLI Ferry (см. tests/FerryRecvTool.cpp).
add_executable(ferry-recv-tool EXCLUDE_FROM_ALL
    tests/FerryRecvTool.cpp
    src/ferry/FerryVolume.cpp
    src/ferry/FerryDisk.cpp
    src/ferry/FerryReceiver.cpp
)
target_link_libraries(ferry-recv-tool PRIVATE ferry-cng Qt6::Core Qt6::Network Qt6::WebSockets)
add_executable(ferry-send-tool EXCLUDE_FROM_ALL
    tests/FerrySendTool.cpp
    src/ferry/FerryCargo.cpp
    src/ferry/FerryVolume.cpp
    src/ferry/FerryDisk.cpp
    src/ferry/FerrySender.cpp
)
target_link_libraries(ferry-send-tool PRIVATE ferry-cng Qt6::Core Qt6::Network Qt6::WebSockets)

# Разметка чата: разбор, подсветка кода и разрезание длинных сообщений.
#   cmake --build out/build/debug --target chat-markup-test
add_executable(chat-markup-test EXCLUDE_FROM_ALL
    tests/ChatMarkupTest.cpp
    src/ChatMarkup.cpp
    src/ChatMarkup.h
)
target_link_libraries(chat-markup-test PRIVATE Qt6::Core Qt6::Gui)
if(MSVC)
    target_compile_options(chat-markup-test PRIVATE /utf-8)
endif()

qt_add_executable(Win11Client
    src/main.cpp
    src/SysBridge.cpp
    src/HistoryStore.cpp
    src/MediaSettings.cpp
    src/ScreenSources.cpp
    src/GlobalHotkeys.cpp
    src/WheelHook.cpp
    src/Relaunch.cpp
    src/CaptureShield.cpp
    src/PipHelper.cpp
    src/HotkeySpec.cpp
    src/ChatMarkup.cpp
    src/net/ApiClient.cpp
    src/net/AuthController.cpp
    src/net/RoomController.cpp
    src/net/SignalingClient.cpp
    src/net/SignalingLink.cpp
    src/net/ChatImages.cpp
    src/net/ChatModel.cpp
    src/net/PersonalRoomController.cpp
    src/net/LinkController.cpp
    src/net/UpdateChecker.cpp
    src/net/ServerInfoController.cpp
    src/net/LinkPreviews.cpp
    src/Cli.cpp
    src/media/AudioEngine.cpp
    src/media/AudioWorker.cpp
    src/media/AutoGain.cpp
    src/media/Denoiser.cpp
    src/media/EchoCanceller.cpp
    src/media/ScreenAudioCapture.cpp
    src/media/VideoDecoder.cpp
    src/media/VideoEncoder.cpp
    src/media/VideoSendWorker.cpp
    src/media/VideoRecvWorker.cpp
    src/media/ScreenCapturer.cpp
    src/media/VideoEngine.cpp
    src/media/MediaStats.cpp
    src/media/UiSounds.cpp
    src/crypto/E2eCipher.cpp
    src/crypto/E2eController.cpp
    src/ferry/FerryVolume.cpp
    src/ferry/FerryDisk.cpp
    src/ferry/FerryReceiver.cpp
    src/ferry/FerryTransfer.cpp
    src/ferry/FerryHub.cpp
    src/ferry/FerryCargo.cpp
    src/ferry/FerrySender.cpp
    src/ferry/FerryOutgoing.cpp
    # Значок приложения. В qrc он НЕ нужен: ресурс Windows и ресурс Qt — разные
    # механизмы, класть .ico в оба означало бы носить его дважды.
    resources/app.rc
)

# The Theme and MockData QML files are exposed to every screen as singletons.
set_source_files_properties(qml/Theme.qml    PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set_source_files_properties(qml/MockData.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set_source_files_properties(qml/FerryStyle.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(Win11Client
    URI MeetUp
    VERSION 1.0
    QML_FILES
        qml/Main.qml
        qml/Theme.qml
        qml/MockData.qml
        qml/BrandMark.qml
        qml/AppIcon.qml
        qml/AppButton.qml
        qml/IconButton.qml
        qml/Field.qml
        qml/AppInput.qml
        qml/AppToggle.qml
        qml/SoonChip.qml
        qml/SegmentedControl.qml
        qml/SettingSwitch.qml
        qml/SettingsCombo.qml
        qml/PercentSlider.qml
        qml/StepSlider.qml
        qml/TextLink.qml
        qml/SharePopup.qml
        qml/UpdatePill.qml
        qml/KeyBind.qml
        qml/Card.qml
        qml/Badge.qml
        qml/Divider.qml
        qml/Avatar.qml
        qml/LinkRow.qml
        qml/AppModal.qml
        qml/ServerInfoModal.qml
        qml/ServerInfoPanel.qml
        qml/LinkBar.qml
        qml/AuthScaffold.qml
        qml/VideoTile.qml
        qml/LockPlate.qml
        qml/PeerVolumePopup.qml
        qml/ChatMessage.qml
        qml/ChatCode.qml
        qml/ChatTool.qml
        qml/ChatView.qml
        qml/ChatPipWindow.qml
        qml/ChatPoppedPlate.qml
        qml/DotField.qml
        qml/ImageLightbox.qml
        qml/MiniStage.qml
        qml/LinkPreviewCard.qml
        qml/FerryStyle.qml
        qml/FerryScene.qml
        qml/FerryCard.qml
        qml/FerryKit.qml
        qml/FerrySendSheet.qml
        qml/ControlDock.qml
        qml/SettingsModal.qml
        qml/SettingsAudio.qml
        qml/SettingsVideo.qml
        qml/SettingsShare.qml
        qml/SettingsCrypto.qml
        qml/SettingsKeys.qml
        qml/SettingsInterface.qml
        qml/SettingsFerry.qml
        qml/SettingsStats.qml
        qml/SettingsAbout.qml
        qml/ScreenPickerModal.qml
        qml/ScreenStage.qml
        qml/PinnedStage.qml
        qml/PipButton.qml
        qml/PipVolume.qml
        qml/PoppedPlate.qml
        qml/PipWindow.qml
        qml/PipEdges.qml
        qml/CallStrip.qml
        qml/PipOsd.qml
        qml/LoginScreen.qml
        qml/RegisterScreen.qml
        qml/AnonLobbyScreen.qml
        qml/HomeScreen.qml
        qml/ConferenceScreen.qml
    RESOURCES
        resources/fonts/Unbounded.ttf
        resources/fonts/Manrope.ttf
        resources/fonts/SpaceGrotesk.ttf
        # IBM Plex — язык карточки Ferry (OFL, текст лицензии рядом).
        resources/fonts/IBMPlexSans.ttf
        resources/fonts/IBMPlexMono-Regular.ttf
        resources/fonts/IBMPlexMono-Medium.ttf
        resources/fonts/IBMPlexMono-SemiBold.ttf
        # Сцены карточки Ferry — с досок макета, см. FerryScene.qml.
        resources/ferry/boat.svg
        resources/ferry/boat-seal.svg
        resources/ferry/boat-wait.svg
        resources/ferry/boat-home.svg
        resources/ferry/boat-seed.svg
        resources/ferry/boat-ghost.svg
        resources/ferry/pier-left.svg
        resources/ferry/pier-right.svg
        resources/ferry/pier-cargo.svg
        resources/ferry/pier-empty.svg
        resources/ferry/lighthouse.svg
        resources/ferry/buoy.svg
        resources/ferry/sun.svg
        resources/ferry/wave.svg
        resources/icons/mic.svg
        resources/icons/mic-off.svg
        resources/icons/video.svg
        resources/icons/video-off.svg
        resources/icons/screen.svg
        resources/icons/phone-off.svg
        resources/icons/chat.svg
        resources/icons/users.svg
        resources/icons/settings.svg
        resources/icons/arrow-right.svg
        resources/icons/send.svg
        resources/icons/x.svg
        resources/icons/check.svg
        resources/icons/plus.svg
        resources/icons/sun.svg
        resources/icons/moon.svg
        resources/icons/copy.svg
        resources/icons/link.svg
        resources/icons/image.svg
        resources/icons/paperclip.svg
        resources/icons/more.svg
        resources/icons/maximize.svg
        resources/icons/minimize.svg
        resources/icons/volume.svg
        resources/icons/volume-off.svg
        resources/icons/lock.svg
        resources/icons/keyboard.svg
        resources/icons/activity.svg
        resources/icons/layout.svg
        resources/icons/info.svg
        resources/icons/pip.svg
        resources/icons/pip-return.svg
        resources/icons/app-window.svg
        resources/icons/file.svg
        resources/icons/folder.svg
        resources/icons/smile.svg
        resources/icons/arrow-up.svg
        resources/icons/arrow-down.svg
        resources/icons/reply.svg
        resources/icons/code.svg
        resources/icons/click-through.svg
        resources/icons/opacity.svg
        # Знак: две готовые заготовки под тему (см. BrandMark.qml).
        resources/brand/meetup-mark-light.svg
        resources/brand/meetup-mark-dark.svg
        # Звуки интерфейса: одно семейство из одного тембра, различаются числом
        # нот и направлением интервала (см. src/media/UiSounds.cpp). Все — 48 кГц
        # моно 16 бит без сжатия: QSoundEffect играет только такой PCM.
        resources/sounds/toggle-on.wav
        resources/sounds/toggle-off.wav
        resources/sounds/deafen-on.wav
        resources/sounds/deafen-off.wav
        resources/sounds/message.wav
        resources/sounds/peer-join.wav
        resources/sounds/peer-leave.wav
        resources/sounds/share-on.wav
        resources/sounds/share-off.wav
        resources/sounds/room-join.wav
)

# Версия одна на весь проект: CMake → QML (Qt.application.version в разделе
# «О программе»). Разъезжающиеся номера в интерфейсе и в сборке — классика.
target_compile_definitions(Win11Client PRIVATE APP_VERSION="${PROJECT_VERSION}")

# Откуда клиент берёт обновления: репозиторий GitHub в виде "владелец/имя".
# Вынесено в переменную, а не вшито в код, ровно ради форков: тот, кто соберёт
# свой клиент, должен обновляться из своего репозитория, а не из чужого.
# Пустое значение выключает проверку целиком (см. UpdateChecker::check).
set(UPDATE_REPO "vi5vi5vi5/MeetUp" CACHE STRING "GitHub repo for client updates (owner/name)")
target_compile_definitions(Win11Client PRIVATE UPDATE_REPO="${UPDATE_REPO}")

set_target_properties(Win11Client PROPERTIES
    WIN32_EXECUTABLE ON
    MACOSX_BUNDLE OFF
)

target_link_libraries(Win11Client PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Network
    Qt6::WebSockets
    Qt6::Multimedia
    # Приватный модуль — ради QCapturableWindowPrivate: публичного доступа к
    # хендлу перечисленного окна нет, а без него нельзя ни отсеять «призраки»
    # системы из списка, ни снять предпросмотр (см. src/ScreenSources.cpp).
    Qt6::MultimediaPrivate
    # …и ради QPlatformNativeInterface: HMONITOR у QScreen лежит только внутри
    # платформенного плагина, а без точного соответствия «экран Qt <-> монитор
    # Windows» на двух мониторах разъезжается курсор в демонстрации.
    Qt6::GuiPrivate
    Opus::opus
    rnnoise
    ferry-cng
)

if(WIN32)
    # dwmapi — проверка «окно скрыто композитором» (свёрнутые UWP-призраки);
    # user32/gdi32 — PrintWindow и DIB для миниатюр окон;
    # mmdevapi/ole32 — ActivateAudioInterfaceAsync и COM для захвата звука
    # приложений (process loopback, см. ScreenAudioCapture);
    # bcrypt — AES-256-GCM и PBKDF2 для сквозного шифрования (CNG есть в самой
    # Windows, поэтому OpenSSL в дистрибутив не едет, см. src/crypto);
    # windowsapp/d3d11/dxgi — Windows.Graphics.Capture: свой захват экрана и
    # окон (см. src/media/ScreenCapturer.cpp). Всё это части Windows SDK,
    # внешних зависимостей захват не добавляет вовсе.
    # comctl32 — SetWindowSubclass для окон «картинка в картинке» (PipHelper):
    # WM_SIZING и WM_MOVING до нативного фильтра Qt не доходят.
    target_link_libraries(Win11Client PRIVATE dwmapi user32 gdi32 mmdevapi ole32 bcrypt
                                              windowsapp d3d11 dxgi comctl32)
endif()

# FFmpeg из vcpkg не даёт CMake-целей — только переменные Find-модуля.
target_include_directories(Win11Client PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(Win11Client PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(Win11Client PRIVATE ${FFMPEG_LIBRARIES})

# SpeexDSP — те же две переменные, что нашли выше.
target_include_directories(Win11Client PRIVATE ${SPEEXDSP_INCLUDE_DIR})
target_link_libraries(Win11Client PRIVATE ${SPEEXDSP_LIBRARY})
