// Private unity fragment; included by AC4Tools.cpp inside its namespace.
bool ShutdownRuntime() {
    g_stopping.store(true);
    StateGuard stateGuard(g_stateLock);
    g_menuOpen = false;
    ReleaseMenuInputState();
    g_noclipEnabled = false;
    g_finishingGameState = true;
    UpdateNoclipStateImpl();
    g_finishingGameState = false;
    // Stop native toggles before restoring their entry points.
    g_enabled = g_allyGodmode = g_playerGodmode = g_infiniteBreath = false;
    g_noFallDamage = g_lockConsumables = g_freeCamEnabled = g_noReload = false;
    g_freezeMissionTimer = false;
    g_timeScaleInterval = 10000;
    PublishCaveState();
    const bool hooksDisabled = g_hooks.DisableAll();
    const bool patchesRestored = g_patches.RestoreFrom();
    if (g_gameWindow && g_originalWndProc &&
        reinterpret_cast<WNDPROC>(GetWindowLongPtrA(g_gameWindow, GWLP_WNDPROC)) == WndProc) {
        SetWindowLongPtrA(g_gameWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_originalWndProc.load()));
    }
    if (g_imguiReady) {
        ImGui_ImplDX11_Shutdown(); ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(); g_imguiReady = false;
    }
    ReleaseRenderTarget();
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
    ReleasePolledControllerDevices();
    g_caves.ReleaseUnpublished();
    g_hooks.ReleaseIfUnused();
    // Published caves and MinHook trampolines remain valid for in-flight returns.
    Log(hooksDisabled && patchesRestored ? "AC4Tools stopped; owned hooks and patches disabled." :
        "AC4Tools stopped with retained patch sites; restart the game before using another version.");
    if (g_consoleMutex) { CloseHandle(g_consoleMutex); g_consoleMutex = nullptr; }
    if (g_consoleReady) {
        if (g_consoleOut) { fclose(g_consoleOut); g_consoleOut = nullptr; }
        if (g_consoleErr) { fclose(g_consoleErr); g_consoleErr = nullptr; }
        FreeConsole(); g_consoleReady = false;
    }
    g_stopped.store(true);
    return hooksDisabled && patchesRestored;
}

DWORD WINAPI MainThread(void*) {
    if (!IsTargetGameProcess()) { g_stopped.store(true); return 0; }
    int diagnosticMode = 0;
    {
        StateGuard stateGuard(g_stateLock);
        InitModuleDir(); InitGameInfo(); LoadConfig(); LogGameInfo();
        if (!g_supportedBuild) {
            if (!g_deferredGameplayBuild) LogWarn("Gameplay disabled: supported SHA256 and image base are required.");
            char path[MAX_PATH]{};
            ConfigPath(path, sizeof(path));
            diagnosticMode = GetPrivateProfileIntA("System", "EnableUnsupportedOverlay", 0, path);
            if (diagnosticMode != 1 && diagnosticMode != 2) {
                LogWarn("Unsupported executable: AC4Tools stopped before installing any hooks. EnableUnsupportedOverlay=1 opts into deferred diagnostics; 2 selects a forwarding-only probe.");
                g_stopping.store(true);
                g_stopped.store(true);
                return 0;
            }
            if (g_deferredGameplayBuild && diagnosticMode == 1) {
                LogWarn("Experimental gameplay profile selected; activation deferred. Input hooks and window subclassing remain disabled.");
            } else {
                LogWarn("Diagnostic mode: gameplay and input hooks remain disabled.");
            }
            Logf("Deferred diagnostics mode %d: no hooks until the menu hotkey is pressed and released in the foreground game.", diagnosticMode);
        }
    }
    if (!g_supportedBuild) {
        // No DXGI discovery, hooks or ImGui before the user explicitly activates
        // diagnostics from the running game. Require a fresh press in this process.
        bool armed = false;
        bool pressed = false;
        while (!g_stopping.load()) {
            DWORD pid = 0;
            HWND foreground = GetForegroundWindow();
            if (foreground) GetWindowThreadProcessId(foreground, &pid);
            const bool down = g_menuHotkey != 0 && (GetAsyncKeyState(g_menuHotkey) & 0x8000) != 0;
            if (pid != GetCurrentProcessId()) {
                armed = false;
                pressed = false;
            } else if (!down) {
                if (pressed) break;
                armed = true;
            } else if (armed) {
                pressed = true;
            }
            Sleep(25);
        }
        if (g_stopping.load()) { g_stopped.store(true); return 0; }
    }
    {
        StateGuard stateGuard(g_stateLock);
        if (g_stopping.load()) { g_stopped.store(true); return 0; }
        if (!g_supportedBuild) {
            g_diagnosticProbeOnly = diagnosticMode == 2;
            g_menuOpen = !g_diagnosticProbeOnly;
            if (g_deferredGameplayBuild && diagnosticMode == 1) {
                g_supportedBuild = true;
                g_toggleHoodReady = g_toggleCrouchReady = true;
                g_freeCamHotkeyReady = g_lockConsumablesHotkeyReady = true;
                LogWarn("Activating experimental gameplay profile; mismatched patches will be refused individually.");
            } else {
                Log(g_diagnosticProbeOnly ? "Activating DXGI forwarding-only probe." : "Activating deferred diagnostic overlay.");
            }
        }
        PublishCaveState();
        if (g_supportedBuild) InstallPatches();
        const bool overlayReady = InstallDx11Hook();
        if (overlayReady && g_supportedBuild && !g_deferredGameplayBuild) {
            InstallDirectInputHook(); InstallKeyboardStateHooks(); InstallXInputHooks();
        }
        if (!overlayReady || !g_hooks.EnableAll()) {
            LogError("Overlay hook setup failed; stopping AC4Tools.");
            g_stopping.store(true);
        }
    }
    while (!g_stopping.load()) {
        Sleep(250);
        StateGuard stateGuard(g_stateLock);
        if (g_stopping.load()) break;
        if (!g_supportedBuild) continue;
        UpdateTimeScaleInterval();
        ApplyNoCannonCooldownPatch(); ApplyStealthModePatch();
        ApplyEagleVisionSprintPatch(); ApplyKillCiviliansNoDesyncPatch();
        MaintainUnlocks(); PublishCaveState();
    }
    ShutdownRuntime();
    return 0;
}
