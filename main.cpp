#include <windows.h>
#include <d3d11.h>
#include <tchar.h>
#include <vector>
#include <string>
#include <cstdio>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "../shared/protocol.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "advapi32.lib")

static ID3D11Device*            g_pd3dDevice = nullptr;
static ID3D11DeviceContext*     g_pd3dDeviceContext = nullptr;
static IDXGISwapChain*          g_pSwapChain = nullptr;
static ID3D11RenderTargetView*  g_mainRenderTargetView = nullptr;

static std::wstring g_TempSysPath;
static HANDLE g_hDevice = INVALID_HANDLE_VALUE;

bool ExtractAndStartDriver(std::string& statusLog) {
    HRSRC hRes = FindResourceW(NULL, MAKEINTRESOURCEW(101), RT_RCDATA);
    if (!hRes) {
        statusLog = "Ошибка: драйвер не найден в ресурсах EXE.";
        return false;
    }
    HGLOBAL hData = LoadResource(NULL, hRes);
    DWORD size = SizeofResource(NULL, hRes);
    void* pBytes = LockResource(hData);

    wchar_t tempDir[MAX_PATH];
    GetTempPathW(MAX_PATH, tempDir);
    g_TempSysPath = std::wstring(tempDir) + L"HybridCacheDrv_portable.sys";

    HANDLE hFile = CreateFileW(g_TempSysPath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hFile, pBytes, size, &written, NULL);
        CloseHandle(hFile);
    }

    SC_HANDLE hSCM = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!hSCM) {
        statusLog = "Запустите программу от имени Администратора!";
        return false;
    }

    SC_HANDLE hService = OpenServiceW(hSCM, L"HybridCacheDrv", SERVICE_ALL_ACCESS);
    if (!hService) {
        hService = CreateServiceW(
            hSCM, L"HybridCacheDrv", L"Hybrid Cache Kernel Engine",
            SERVICE_ALL_ACCESS, SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
            SERVICE_ERROR_NORMAL, g_TempSysPath.c_str(), NULL, NULL, NULL, NULL, NULL
        );
    }

    if (!hService) {
        CloseServiceHandle(hSCM);
        statusLog = "Не удалось создать службу драйвера.";
        return false;
    }

    if (!StartServiceW(hService, 0, NULL)) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            CloseServiceHandle(hService);
            CloseServiceHandle(hSCM);
            statusLog = "Блокировка Windows! Включите Test Mode и перезагрузите ПК.";
            return false;
        }
    }

    CloseServiceHandle(hService);
    CloseServiceHandle(hSCM);

    g_hDevice = CreateFileW(USER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_hDevice == INVALID_HANDLE_VALUE) {
        statusLog = "Драйвер запущен, но нет связи с устройством.";
        return false;
    }

    statusLog = "Ядро активно! Связь с драйвером установлена (Zero-Copy IOCTL).";
    return true;
}

void StopAndCleanupDriver() {
    if (g_hDevice != INVALID_HANDLE_VALUE) {
        CloseHandle(g_hDevice);
        g_hDevice = INVALID_HANDLE_VALUE;
    }
    SC_HANDLE hSCM = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (hSCM) {
        SC_HANDLE hService = OpenServiceW(hSCM, L"HybridCacheDrv", SERVICE_ALL_ACCESS);
        if (hService) {
            SERVICE_STATUS ss;
            ControlService(hService, SERVICE_CONTROL_STOP, &ss);
            DeleteService(hService);
            CloseServiceHandle(hService);
        }
        CloseServiceHandle(hSCM);
    }
    if (!g_TempSysPath.empty()) {
        DeleteFileW(g_TempSysPath.c_str());
    }
}

void EnableWindowsTestMode() {
    ShellExecuteW(NULL, L"runas", L"bcdedit.exe", L"/set testsigning on", NULL, SW_HIDE);
}

std::vector<int> ScanPhysicalDrives() {
    std::vector<int> found;
    for (int i = 0; i < 16; i++) {
        std::wstring path = std::wstring(LR"(\\.\PhysicalDrive)") + std::to_wstring(i);
        HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            found.push_back(i);
            CloseHandle(h);
        }
    }
    return found;
}

bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    if (D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, NULL, &g_pd3dDeviceContext) != S_OK)
        return false;

    ID3D11Texture2D* pBackBuffer = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, NULL, &g_mainRenderTargetView);
    pBackBuffer->Release();
    return true;
}

void CleanupDeviceD3D() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, hInstance, NULL, NULL, NULL, NULL, L"HybridCacheUI", NULL };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"HybridCache Pro — NVMe & RAM Tiering Engine", WS_OVERLAPPEDWINDOW, 100, 100, 960, 640, NULL, NULL, wc.hInstance, NULL);

    if (!CreateDeviceD3D(hwnd)) return 1;
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->AddFontFromFileTTF(R"(C:\Windows\Fonts\segoeui.ttf)", 18.0f, NULL, io.Fonts->GetGlyphRangesCyrillic());

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.FrameRounding = 5.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.09f, 0.11f, 1.00f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.16f, 0.45f, 0.85f, 0.80f);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    std::string driverStatus;
    bool driverReady = ExtractAndStartDriver(driverStatus);
    std::vector<int> physicalDrives = ScanPhysicalDrives();

    CACHE_CONFIG cfg = {};
    cfg.Mode = MODE_MULTI_STRIPE;
    cfg.RamPoolSizeMB = 2048;
    cfg.ChunkSizeKB = 128;
    cfg.ActiveDriveCount = (physicalDrives.size() >= 2) ? 2 : 1;
    cfg.EnableLz4Compression = 1;
    for (int i = 0; i < MAX_STRIPE_DRIVES; i++) {
        cfg.Drives[i].DiskNumber = (i < (int)physicalDrives.size()) ? physicalDrives[i] : 0;
        cfg.Drives[i].IsNvme = 1;
        cfg.Drives[i].AllocatedSize = 16ULL * 1024 * 1024 * 1024;
    }

    CACHE_TELEMETRY tel = {};
    float speedHistory[100] = { 0 };
    int historyOffset = 0;
    uint64_t lastBytesRead = 0;

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessage(&msg, NULL, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (driverReady && g_hDevice != INVALID_HANDLE_VALUE) {
            DWORD ret = 0;
            DeviceIoControl(g_hDevice, IOCTL_CACHE_GET_TELEMETRY, NULL, 0, &tel, sizeof(tel), &ret, NULL);
            float deltaMB = (float)(tel.TotalBytesRead - lastBytesRead) / (1024.0f * 1024.0f) * 60.0f;
            lastBytesRead = tel.TotalBytesRead;
            speedHistory[historyOffset] = deltaMB;
            historyOffset = (historyOffset + 1) % 100;
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("MainDashboard", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);

        ImGui::TextColored(ImVec4(0.3f, 0.8f, 1.0f, 1.0f), "HYBRID CACHE ENGINE v1.0 (KERNEL PORTABLE)");
        ImGui::SameLine(ImGui::GetWindowWidth() - 260);
        if (ImGui::Button("Включить Test Mode (Win 11)", ImVec2(240, 28))) {
            EnableWindowsTestMode();
        }
        ImGui::Separator();

        ImGui::TextColored(driverReady ? ImVec4(0.2f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
            "Статус ядра: %s", driverStatus.c_str());
        if (!driverReady) {
            ImGui::SameLine();
            if (ImGui::Button("Повторить запуск драйвера")) {
                driverReady = ExtractAndStartDriver(driverStatus);
            }
        }

        ImGui::Spacing();
        ImGui::Columns(2, "MainCols", true);

        ImGui::Text("1. ВЫБОР РЕЖИМА РАБОТЫ");
        ImGui::RadioButton("Отключено (Bypass)", (int*)&cfg.Mode, MODE_DISABLED);
        ImGui::RadioButton("Режим 1: RAM -> M.2 (Расширение ОЗУ со сжатием LZ4)", (int*)&cfg.Mode, MODE_RAM_TO_NVME);
        ImGui::RadioButton("Режим 2: M.2 / SSD -> RAM (Параллельный Striping 2-4 диска)", (int*)&cfg.Mode, MODE_MULTI_STRIPE);

        ImGui::Spacing();
        ImGui::SliderInt("Горячий пул RAM (МБ)", (int*)&cfg.RamPoolSizeMB, 256, 16384);
        const char* chunks[] = { "64 КБ", "128 КБ", "256 КБ" };
        static int chunkIdx = 1;
if (ImGui::Combo("Размер блока стрипинга", &chunkIdx, chunks, 3)) {
cfg.ChunkSizeKB = (chunkIdx == 0) ? 64 : (chunkIdx == 1 ? 128 : 256);
}
bool lz4 = cfg.EnableLz4Compression != 0;
if (ImGui::Checkbox("Сжатие холодных страниц на лету (LZ4)", &lz4)) {
cfg.EnableLz4Compression = lz4 ? 1 : 0;
}

ImGui::Spacing();
ImGui::Text("2. ПУЛ НАКОПИТЕЛЕЙ (ПАРАЛЛЕЛЬНЫЙ ДОСТУП)");
ImGui::SliderInt("Активных дисков в пуле", (int*)&cfg.ActiveDriveCount, 1, MAX_STRIPE_DRIVES);
for (uint32_t i = 0; i < cfg.ActiveDriveCount; i++) {
ImGui::PushID(i);
ImGui::InputInt("Физический диск #", (int*)&cfg.Drives[i].DiskNumber);
ImGui::SameLine();
bool isNvme = cfg.Drives[i].IsNvme != 0;
if (ImGui::Checkbox("M.2 NVMe (Быстрый)", &isNvme)) {
cfg.Drives[i].IsNvme = isNvme ? 1 : 0;
}
ImGui::PopID();
}

ImGui::Spacing();
if (ImGui::Button("ПРИМЕНИТЬ В ЯДРЕ", ImVec2(200, 38))) {
if (driverReady && g_hDevice != INVALID_HANDLE_VALUE) {
DWORD ret = 0;
DeviceIoControl(g_hDevice, IOCTL_CACHE_SET_CONFIG, &cfg, sizeof(cfg), NULL, 0, &ret, NULL);
}
}
ImGui::SameLine();
if (ImGui::Button("СБРОСИТЬ КЭШ", ImVec2(150, 38))) {
if (driverReady && g_hDevice != INVALID_HANDLE_VALUE) {
DWORD ret = 0;
DeviceIoControl(g_hDevice, IOCTL_CACHE_FLUSH_ALL, NULL, 0, NULL, 0, &ret, NULL);
}
}

ImGui::NextColumn();

ImGui::Text("ТЕЛЕМЕТРИЯ В РЕАЛЬНОМ ВРЕМЕНИ");
ImGui::PlotLines("##SpeedGraph", speedHistory, 100, historyOffset, "Поток чтения кэша (МБ/с)", 0.0f, 15000.0f, ImVec2(-1, 140));

ImGui::Spacing();
ImGui::Text("Прочитано через кэш: %.2f ГБ", tel.TotalBytesRead / (1024.0 * 1024.0 * 1024.0));
ImGui::Text("Сэкономлено сжатием: %.2f МБ", tel.CompressedBytesSaved / (1024.0 * 1024.0));
ImGui::Text("Выделено в ядре RAM: %u МБ (NonPagedPoolNx)", tel.CurrentRamUsedMB);
ImGui::Text("Средняя задержка DMA: %u мкс", tel.AvgLatencyMicroseconds);
ImGui::Text("Попаданий в кэш (Hit): %llu", tel.CacheHits);

ImGui::Columns(1);
ImGui::End();

ImGui::Render();
const float clear_color[4] = { 0.08f, 0.09f, 0.11f, 1.0f };
g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, NULL);
g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
g_pSwapChain->Present(1, 0);
}

ImGui_ImplDX11_Shutdown();
ImGui_ImplWin32_Shutdown();
ImGui::DestroyContext();
CleanupDeviceD3D();
StopAndCleanupDriver();

return 0;
}

