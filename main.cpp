// Подключаем необходимые заголовочные файлы Windows API
#include <windows.h>          // Основные функции Windows API
#include <mmdeviceapi.h>      // Для работы с аудиоустройствами
#include <endpointvolume.h>   // Для управления громкостью
#include <shellapi.h>         // Для работы с панелью задач
#include <algorithm>          // Для std::min и std::max
#include <cmath>              // Математические функции

// Подключаем библиотеки для линковщика
#pragma comment(lib, "Ole32.lib")    // COM-библиотека
#pragma comment(lib, "Shell32.lib")  // Библиотека shell (панель задач)
#pragma comment(lib, "gdi32.lib")    // Библиотека графики (для рисования OSD)

// Глобальные переменные программы
static IAudioEndpointVolume* g_pVolume = nullptr;  // Интерфейс для управления громкостью
static HHOOK g_hMouseHook = nullptr;               // Хук для перехвата событий мыши
static HWND g_hOSDWindow = nullptr;                // Окно для отображения индикатора громкости
static UINT_PTR g_timerId = 0;                     // ID таймера для автоскрытия OSD

// Функция для получения интерфейса управления громкостью системы
// Возвращает true при успехе, false при ошибке
bool GetVolumeInterface(IAudioEndpointVolume** ppVolume) {
    HRESULT hr;  // Переменная для хранения результатов COM-операций
    IMMDeviceEnumerator* pEnumerator = nullptr;  // Перечислитель аудиоустройств
    IMMDevice* pDevice = nullptr;                // Аудиоустройство

    // Создаём экземпляр перечислителя аудиоустройств через COM
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator);
    if (FAILED(hr)) return false;  // Если не удалось создать - выходим с ошибкой

    // Получаем устройство воспроизведения по умолчанию
    // eRender - устройство вывода (динамики/наушники), eConsole - роль по умолчанию
    hr = pEnumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
    if (FAILED(hr)) {
        pEnumerator->Release();  // Освобождаем ресурсы перед выходом
        return false;
    }

    // Активируем интерфейс управления громкостью для полученного устройства
    hr = pDevice->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)ppVolume);

    // Освобождаем промежуточные COM-объекты (они больше не нужны)
    pDevice->Release();
    pEnumerator->Release();

    return SUCCEEDED(hr);  // Возвращаем результат активации интерфейса
}

// Функция проверяет, находится ли курсор мыши над панелью задач
// Возвращает true, если курсор над панелью задач, иначе false
bool IsMouseOverTaskbar() {
    POINT pt;  // Структура для хранения координат курсора
    GetCursorPos(&pt);  // Получаем текущие координаты курсора на экране

    // Создаём структуру для получения данных о панели задач
    APPBARDATA abd = { sizeof(abd) };  // Инициализируем размер структуры

    // Находим окно панели задач по его классу "Shell_TrayWnd"
    abd.hWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!abd.hWnd) return false;  // Если панель задач не найдена - выходим

    // Получаем позицию и размеры панели задач на экране
    SHAppBarMessage(ABM_GETTASKBARPOS, &abd);
    RECT rc = abd.rc;  // Прямоугольник с координатами панели задач

    // Проверяем, находится ли точка курсора внутри прямоугольника панели задач
    return PtInRect(&rc, pt);
}

// Функция отображения индикатора громкости на экране (OSD - On-Screen Display)
// Параметр volume не используется, так как текущая громкость запрашивается при отрисовке
void ShowVolumeOSD(float volume) {
    if (g_hOSDWindow) {
        // Помечаем окно как требующее перерисовки
        // TRUE означает, что фон будет очищен перед перерисовкой
        InvalidateRect(g_hOSDWindow, nullptr, TRUE);

        // Делаем окно видимым (если оно было скрыто)
        ShowWindow(g_hOSDWindow, SW_SHOW);

        // Если уже есть активный таймер автоскрытия - останавливаем его
        if (g_timerId) {
            KillTimer(g_hOSDWindow, g_timerId);
        }

        // Запускаем новый таймер на 2000 мс (2 секунды)
        // После истечения времени окно автоматически скроется
        g_timerId = SetTimer(g_hOSDWindow, 1, 2000, nullptr);
    }
}

// Оконная процедура для окна индикатора громкости (OSD)
// Обрабатывает все сообщения, приходящие в окно OSD
LRESULT CALLBACK OSDWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_TIMER:  // Сообщение от таймера - пора скрыть окно
        ShowWindow(hwnd, SW_HIDE);    // Скрываем окно
        KillTimer(hwnd, g_timerId);   // Останавливаем таймер
        g_timerId = 0;                // Обнуляем ID таймера
        break;

    case WM_PAINT: {  // Сообщение о необходимости перерисовки окна
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);  // Начинаем рисование, получаем контекст устройства

        RECT rc;
        GetClientRect(hwnd, &rc);  // Получаем размеры клиентской области окна

        // === Рисуем фон окна ===
        // Создаём кисть тёмно-серого цвета для фона
        HBRUSH bgBrush = CreateSolidBrush(RGB(30, 30, 30));
        FillRect(hdc, &rc, bgBrush);  // Заливаем весь прямоугольник окна
        DeleteObject(bgBrush);         // Удаляем кисть (освобождаем ресурсы)

        // === Получаем текущий уровень громкости ===
        float volume = 0.0f;  // Громкость от 0.0 (0%) до 1.0 (100%)
        if (g_pVolume) {
            // Запрашиваем текущую громкость у системы
            g_pVolume->GetMasterVolumeLevelScalar(&volume);
        }

        // === Вычисляем размеры и позицию индикатора громкости ===
        int barWidth = 300;   // Ширина полосы громкости в пикселях
        int barHeight = 20;   // Высота полосы громкости в пикселях
        int barX = (rc.right - barWidth) / 2;   // Центрируем по горизонтали
        int barY = (rc.bottom - barHeight) / 2; // Центрируем по вертикали

        // === Рисуем фон полосы громкости ===
        HBRUSH barBg = CreateSolidBrush(RGB(60, 60, 60));  // Тёмно-серая кисть
        RECT barRect = {barX, barY, barX + barWidth, barY + barHeight};
        FillRect(hdc, &barRect, barBg);
        DeleteObject(barBg);

        // === Рисуем заполненную часть полосы (текущий уровень громкости) ===
        int fillWidth = static_cast<int>(barWidth * volume);  // Ширина = полная_ширина * процент_громкости
        HBRUSH fillBrush = CreateSolidBrush(RGB(0, 120, 215));  // Синяя кисть (цвет Windows)
        RECT fillRect = {barX, barY, barX + fillWidth, barY + barHeight};
        FillRect(hdc, &fillRect, fillBrush);
        DeleteObject(fillBrush);

        // === Рисуем текст с процентами громкости ===
        wchar_t text[32];
        // Форматируем текст: преобразуем 0.0-1.0 в проценты 0-100
        swprintf(text, 32, L"%d%%", static_cast<int>(volume * 100));
        SetBkMode(hdc, TRANSPARENT);           // Прозрачный фон текста
        SetTextColor(hdc, RGB(255, 255, 255)); // Белый цвет текста
        // Рисуем текст по центру окна
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        EndPaint(hwnd, &ps);  // Завершаем рисование
        break;
    }
    default:
        // Все остальные сообщения обрабатываются стандартной оконной процедурой
        return DefWindowProc(hwnd, msg, wParam, lParam);
    }
    return 0;
}

// Процедура обработки низкоуровневых событий мыши (хук)
// Перехватывает все события мыши в системе до того, как они достигнут окон приложений
LRESULT CALLBACK MouseHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    // nCode >= 0 означает, что нужно обработать событие
    // WM_MOUSEWHEEL - событие прокрутки колеса мыши
    if (nCode >= 0 && wParam == WM_MOUSEWHEEL) {
        // Проверяем: курсор над панелью задач И интерфейс громкости инициализирован
        if (IsMouseOverTaskbar() && g_pVolume) {
            // Получаем детальную информацию о событии мыши
            MSLLHOOKSTRUCT* pMouseStruct = (MSLLHOOKSTRUCT*)lParam;

            // Извлекаем направление прокрутки из старшего слова mouseData
            // delta > 0 - прокрутка вверх (увеличить громкость)
            // delta < 0 - прокрутка вниз (уменьшить громкость)
            short delta = HIWORD(pMouseStruct->mouseData);

            // Вычисляем шаг изменения громкости
            // WHEEL_DELTA (120) - стандартная величина одного "щелчка" колеса
            // 0.02f (2%) - шаг изменения громкости за один щелчок
            float step = 0.02f * (delta / static_cast<float>(WHEEL_DELTA));

            // Получаем текущий уровень громкости (от 0.0 до 1.0)
            float current = 0.0f;
            g_pVolume->GetMasterVolumeLevelScalar(&current);

            // Вычисляем новое значение громкости
            // std::max гарантирует, что значение не меньше 0.0
            // std::min гарантирует, что значение не больше 1.0
            // Скобки вокруг std::min и std::max нужны из-за макросов Windows min/max
            float newVol = (std::min)((std::max)(current + step, 0.0f), 1.0f);

            // Устанавливаем новое значение громкости в системе
            g_pVolume->SetMasterVolumeLevelScalar(newVol, nullptr);

            // Показываем индикатор громкости на экране
            ShowVolumeOSD(newVol);

            // Возвращаем 1, чтобы заблокировать дальнейшую обработку события
            // Это предотвращает другие действия при прокрутке над панелью задач
            return 1;
        }
    }

    // Передаём событие следующему хуку в цепочке (если он есть)
    return CallNextHookEx(g_hMouseHook, nCode, wParam, lParam);
}

// Главная функция программы (точка входа для GUI-приложения Windows)
// hInst - дескриптор текущего экземпляра приложения
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    // === Шаг 1: Инициализация COM (Component Object Model) ===
    // COM необходим для работы с аудиоустройствами Windows
    HRESULT hr = CoInitialize(nullptr);
    if (FAILED(hr)) return 1;  // Если не удалось инициализировать - завершаем программу

    // === Шаг 2: Получаем интерфейс управления громкостью ===
    if (!GetVolumeInterface(&g_pVolume)) {
        CoUninitialize();  // Очищаем COM перед выходом
        return 1;
    }

    // === Шаг 3: Регистрируем класс окна для индикатора громкости (OSD) ===
    WNDCLASSW wc = {};                   // Структура описания класса окна
    wc.lpfnWndProc = OSDWndProc;        // Указатель на оконную процедуру
    wc.hInstance = hInst;               // Дескриптор приложения
    wc.lpszClassName = L"VolumeOSD";    // Уникальное имя класса окна
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);  // Чёрный фон
    RegisterClassW(&wc);                // Регистрируем класс в системе

    // === Шаг 4: Вычисляем позицию и размеры окна OSD ===
    int screenWidth = GetSystemMetrics(SM_CXSCREEN);  // Получаем ширину экрана
    int osdWidth = 400;                               // Ширина окна OSD
    int osdHeight = 80;                               // Высота окна OSD
    int osdX = (screenWidth - osdWidth) / 2;          // Центрируем по горизонтали
    int osdY = 50;                                    // Отступ от верхнего края экрана

    // === Шаг 5: Создаём окно индикатора громкости ===
    g_hOSDWindow = CreateWindowExW(
        // Расширенные стили окна:
        WS_EX_TOPMOST |      // Окно всегда поверх других окон
        WS_EX_LAYERED |      // Позволяет настроить прозрачность
        WS_EX_TOOLWINDOW |   // Окно-инструмент (не показывается на панели задач)
        WS_EX_NOACTIVATE,    // Окно не получает фокус при показе
        L"VolumeOSD",        // Имя класса окна
        L"",                 // Заголовок окна (пустой)
        WS_POPUP,            // Стиль окна: всплывающее без рамок
        osdX, osdY,          // Координаты X, Y
        osdWidth, osdHeight, // Ширина и высота
        nullptr, nullptr,    // Родительское окно и меню (нет)
        hInst, nullptr       // Дескриптор приложения и доп. параметры
    );

    // Устанавливаем прозрачность окна (230 из 255 = ~90% непрозрачности)
    SetLayeredWindowAttributes(g_hOSDWindow, 0, 230, LWA_ALPHA);

    // === Шаг 6: Устанавливаем хук для перехвата событий мыши ===
    // WH_MOUSE_LL - низкоуровневый хук мыши (перехватывает все события в системе)
    // NULL - модуль текущего процесса
    // 0 - перехватывать события всех потоков
    g_hMouseHook = SetWindowsHookEx(WH_MOUSE_LL, MouseHookProc, NULL, 0);
    if (!g_hMouseHook) {
        // Если не удалось установить хук - очищаем ресурсы и выходим
        g_pVolume->Release();
        CoUninitialize();
        return 1;
    }

    // === Шаг 7: Запускаем цикл обработки сообщений ===
    // Все GUI-приложения Windows работают на основе цикла сообщений
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {  // Получаем сообщение из очереди
        TranslateMessage(&msg);  // Транслируем виртуальные клавиши в символы
        DispatchMessage(&msg);   // Отправляем сообщение в оконную процедуру
    }
    // Цикл завершается, когда приходит сообщение WM_QUIT

    // === Шаг 8: Очистка ресурсов перед завершением программы ===
    UnhookWindowsHookEx(g_hMouseHook);  // Удаляем хук мыши
    if (g_pVolume) g_pVolume->Release(); // Освобождаем интерфейс громкости
    CoUninitialize();                    // Деинициализируем COM

    return 0;  // Завершение программы
}