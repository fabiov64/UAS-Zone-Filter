/*
 * main_win.cpp — native Windows front-end for UAS Zone Filter.
 *
 * Mirrors the macOS front-end (main.m) but uses Win32 for the window and
 * Microsoft Edge WebView2 to host the Leaflet map. All non-UI logic lives in
 * the shared portable core (core.c / core.h).
 *
 * The JavaScript in the map page talks to native code through
 * window.chrome.webview.postMessage(JSON.stringify({ch, data})); see uasPost()
 * in build_map_html(). WebView2 delivers it to WebMessageReceived below.
 *
 * Modes:
 *   (no args)                    file picker, then show the map window
 *   <input.json>                 show the map window on the given file
 *   --convert <in269> <out318>   headless ED-269 -> ED-318 conversion, then exit
 *   --filter  <in> <lat> <lon> <r>  headless filter, prints zone ids, then exit
 */

#ifndef UNICODE
#define UNICODE
#endif

#include <windows.h>
#include <wrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <string>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#include "WebView2.h"

extern "C" {
#include "core.h"
#include "json.h"
}

using namespace Microsoft::WRL;

/* ---- global UI state ---- */
static ComPtr<ICoreWebView2Controller> g_controller;
static ComPtr<ICoreWebView2>           g_webview;
static HWND    g_hwnd        = nullptr;
static std::wstring g_mapDir;          /* temp folder served via the virtual host */

/* The map HTML is served from this virtual host (mapped to g_mapDir). Using a
 * real https origin — rather than NavigateToString (about:blank, ~2 MB cap) or
 * a file:// URL — means tile requests carry a valid https Referer, which is
 * what the OpenStreetMap tile servers require, and imposes no size limit. */
#define MAP_HOST L"uas.local"
#define MAP_URL  L"https://" MAP_HOST L"/uas_map.html"

/* ---- UTF-8 <-> UTF-16 helpers ---- */

static std::wstring utf8_to_wide(const char *s) {
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

static std::string wide_to_utf8(const wchar_t *w) {
    if (!w) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s((size_t)(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

/* ---- platform error dialog (used by the core) ---- */

extern "C" void show_error(const char *msg) {
    fprintf(stderr, "%s\n", msg ? msg : "");
    std::wstring w = utf8_to_wide(msg ? msg : "");
    MessageBoxW(g_hwnd, w.c_str(), L"UAS Zone Filter", MB_OK | MB_ICONERROR);
}

/* ---- (re)generate the map HTML and show it ---- */
/* Writes the HTML into the virtual-host folder and navigates to it. Serving it
 * over a real https origin (see MAP_HOST) keeps OpenStreetMap from blocking the
 * tile requests and avoids the ~2 MB limit of NavigateToString, so the full
 * national dataset renders. */
static void write_map_file() {
    size_t len = 0;
    char  *html = build_map_html(&len);
    std::wstring path = g_mapDir + L"\\uas_map.html";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        WriteFile(h, html, (DWORD)len, &wr, nullptr);
        CloseHandle(h);
    }
    free(html);
}

static void reload_map() {
    if (!g_webview) return;
    write_map_file();
    /* Cache-busting query so a re-navigation after filter/reset always reloads
     * the freshly written file (the query is ignored by the file resolver). */
    static unsigned seq = 0;
    wchar_t url[128];
    _snwprintf_s(url, _countof(url), _TRUNCATE, L"%s?v=%u", MAP_URL, ++seq);
    g_webview->Navigate(url);
}

/* ---- handle a JS -> native message ({ch, data}) ---- */

static void handle_message(const char *jsonUtf8) {
    char  err[128];
    jval *root = json_parse(jsonUtf8, strlen(jsonUtf8), err, sizeof err);
    if (!root) return;

    const char *ch = jstr(jobj_get(root, "ch"));
    if (ch && strcmp(ch, "filter") == 0) {
        jval *d   = jobj_get(root, "data");
        double lat = jnum(jobj_get(d, "lat"));
        double lon = jnum(jobj_get(d, "lon"));
        double r   = jnum(jobj_get(d, "radius"));
        filter_apply(lat, lon, r);
        if (!write_filtered_file()) show_error("Could not write filtered.json.");
        reload_map();
    } else if (ch && strcmp(ch, "reset") == 0) {
        g_filtered = 0;
        reload_map();
    } else if (ch && strcmp(ch, "quit") == 0) {
        DestroyWindow(g_hwnd);
    }
    json_free(root);
}

/* ---- WebView2 bring-up ---- */

static void init_webview(HWND hwnd) {
    wchar_t tmp[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, tmp)) wcscpy_s(tmp, L".\\");
    std::wstring userData = std::wstring(tmp) + L"UASZoneFilter";

    CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userData.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [hwnd](HRESULT hr, ICoreWebView2Environment *env) -> HRESULT {
                if (FAILED(hr) || !env) {
                    show_error("Failed to initialize WebView2. Is the WebView2 Runtime installed?");
                    return hr;
                }
                env->CreateCoreWebView2Controller(
                    hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [](HRESULT hr2, ICoreWebView2Controller *ctrl) -> HRESULT {
                            if (FAILED(hr2) || !ctrl) return hr2;
                            g_controller = ctrl;
                            g_controller->get_CoreWebView2(&g_webview);

                            RECT rc;
                            GetClientRect(g_hwnd, &rc);
                            g_controller->put_Bounds(rc);

                            /* Create the folder that backs the virtual host and
                             * map MAP_HOST to it, so https://uas.local/ serves
                             * our generated HTML. */
                            {
                                wchar_t t[MAX_PATH];
                                if (!GetTempPathW(MAX_PATH, t)) wcscpy_s(t, L".\\");
                                g_mapDir = std::wstring(t) + L"UASZoneFilterMap";
                                CreateDirectoryW(g_mapDir.c_str(), nullptr);

                                ComPtr<ICoreWebView2_3> wv3;
                                if (SUCCEEDED(g_webview.As(&wv3))) {
                                    wv3->SetVirtualHostNameToFolderMapping(
                                        MAP_HOST, g_mapDir.c_str(),
                                        COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                }
                            }

                            EventRegistrationToken tok;
                            g_webview->add_WebMessageReceived(
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT {
                                        LPWSTR raw = nullptr;
                                        if (SUCCEEDED(args->TryGetWebMessageAsString(&raw)) && raw) {
                                            std::string u = wide_to_utf8(raw);
                                            handle_message(u.c_str());
                                            CoTaskMemFree(raw);
                                        }
                                        return S_OK;
                                    }).Get(),
                                &tok);

                            reload_map();
                            return S_OK;
                        }).Get());
                return S_OK;
            }).Get());
}

/* ---- window procedure ---- */

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            if (g_controller) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                g_controller->put_Bounds(rc);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- console attach for the headless modes ---- */

static void ensure_console() {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE *f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        freopen_s(&f, "CONOUT$", "w", stderr);
    }
}

/* ---- entry point ---- */

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    int     argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    /* Headless conversion mode: --convert <in269> <out318> */
    if (argv && argc >= 2 && wcscmp(argv[1], L"--convert") == 0) {
        ensure_console();
        if (argc < 4) { fprintf(stderr, "usage: --convert <in.json> <out.json>\n"); return 2; }
        std::string in = wide_to_utf8(argv[2]), out = wide_to_utf8(argv[3]);
        if (!load_input(in.c_str())) return 1;
        FILE *f = nullptr;
        fopen_s(&f, out.c_str(), "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
        const char *name = g_base_title[0] ? g_base_title : "UAS GeoZones (ED-318)";
        write_ed318(f, name, 0);
        fclose(f);
        fprintf(stderr, "wrote %s (%zu features)\n", out.c_str(), jarr_len(g_features));
        return 0;
    }

    /* Headless filter mode: --filter <in269> <lat> <lon> <radius_m> */
    if (argv && argc >= 2 && wcscmp(argv[1], L"--filter") == 0) {
        ensure_console();
        if (argc < 6) { fprintf(stderr, "usage: --filter <in.json> <lat> <lon> <radius_m>\n"); return 2; }
        std::string in = wide_to_utf8(argv[2]);
        if (!load_input(in.c_str())) return 1;
        filter_apply(_wtof(argv[3]), _wtof(argv[4]), _wtof(argv[5]));
        for (size_t i = 0; i < g_nsel; i++) {
            const char *id = jstr(jobj_get(jarr_at(g_features, g_sel[i]), "identifier"));
            printf("%s\n", id ? id : "");
        }
        return 0;
    }

    /* Interactive GUI mode. */
    char inpath[4096] = "";

    /* First non-flag argument, if any. */
    if (argv && argc >= 2 && argv[1][0] != L'-') {
        std::string p = wide_to_utf8(argv[1]);
        strncpy_s(inpath, sizeof inpath, p.c_str(), _TRUNCATE);
    }

    /* No path argument: show a native Open dialog. */
    if (!inpath[0]) {
        wchar_t file[4096] = L"";
        OPENFILENAMEW ofn;
        ZeroMemory(&ofn, sizeof ofn);
        ofn.lStructSize = sizeof ofn;
        ofn.hwndOwner   = nullptr;
        ofn.lpstrFilter = L"JSON files (*.json, *.json.gz)\0*.json;*.json.gz;*.gz\0All files\0*.*\0";
        ofn.lpstrFile   = file;
        ofn.nMaxFile    = (DWORD)(sizeof(file) / sizeof(file[0]));
        ofn.lpstrTitle  = L"Select an ED-269 or ED-318 file (.json or .json.gz)";
        ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (!GetOpenFileNameW(&ofn)) return 0;
        std::string p = wide_to_utf8(file);
        strncpy_s(inpath, sizeof inpath, p.c_str(), _TRUNCATE);
    }

    if (!load_input(inpath)) return 1;

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"UASZoneFilterWindow";
    RegisterClassW(&wc);

    std::wstring title = g_base_title[0] ? utf8_to_wide(g_base_title)
                                         : std::wstring(L"UAS Zone Filter");
    g_hwnd = CreateWindowW(wc.lpszClassName, title.c_str(),
                           WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           1280, 820, nullptr, nullptr, hInst, nullptr);
    ShowWindow(g_hwnd, nCmdShow);
    UpdateWindow(g_hwnd);

    init_webview(g_hwnd);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    CoUninitialize();
    return (int)m.wParam;
}
