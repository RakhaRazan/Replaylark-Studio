import { lazy, Suspense, useEffect, useRef } from "react";
import {
  rpcBridge,
  type FileDroppedEvent,
  type PlayheadTelemetry,
} from "./bridge/rpc";
import { CommandPalette } from "./components/CommandPalette";
import { GuidedTour } from "./components/GuidedTour";
import { StartScreen } from "./components/StartScreen";
import { StudioHeader } from "./components/StudioHeader";
import { ToastStack } from "./components/ToastStack";
import { I18nProvider } from "./i18n/useI18n";
import { useAppStore } from "./stores/appStore";

// Lazy-loaded heavy Settings Modal (emits as a separate chunk in ui-web/dist/assets/)
const SettingsModal = lazy(() => import("./components/SettingsModal"));

export function App() {
  const store = useAppStore();
  const stageRef = useRef<HTMLDivElement | null>(null);
  const fpsRef = useRef<HTMLSpanElement | null>(null);
  const tcRef = useRef<HTMLSpanElement | null>(null);

  const isVideoWorkspace =
    store.workspace === "tagging" || store.workspace === "editor";
  const anyOverlayOpen =
    store.menuOpen || store.paletteOpen || store.settingsOpen;
  const shouldShowGlViewport =
    Boolean(store.activeProject) && isVideoWorkspace && !anyOverlayOpen;

  // Critical 2015 Child-HWND Airspace Guard: hide native GL child window when
  // StartScreen, Tactics, Report, or any modal/popover overlay is visible.
  useEffect(() => {
    void rpcBridge
      .invoke("viewport.setVisible", { visible: shouldShowGlViewport })
      .catch(() => {});
  }, [shouldShowGlViewport]);

  // Sync ResizeObserver bounding rect to native GL viewport
  useEffect(() => {
    if (!shouldShowGlViewport) return;
    const el = stageRef.current;
    if (!el) return;

    const sendRect = () => {
      const rect = el.getBoundingClientRect();
      const dpr = window.devicePixelRatio || 1;
      void rpcBridge
        .invoke("viewport.setRect", {
          x: Math.round(rect.left),
          y: Math.round(rect.top),
          width: Math.max(1, Math.round(rect.width)),
          height: Math.max(1, Math.round(rect.height)),
          dpr,
        })
        .catch(() => {});
    };

    sendRect();
    const obs = new ResizeObserver(sendRect);
    obs.observe(el);
    window.addEventListener("resize", sendRect);
    return () => {
      obs.disconnect();
      window.removeEventListener("resize", sendRect);
    };
  }, [shouldShowGlViewport]);

  // 60 Hz imperative telemetry subscription (0 Hz React shell re-renders)
  useEffect(() => {
    return rpcBridge.subscribeTelemetry<PlayheadTelemetry>(
      "telemetry.playhead",
      (t) => {
        if (fpsRef.current) {
          fpsRef.current.textContent = `${t.fps.toFixed(1)} FPS`;
        }
        if (tcRef.current) {
          const totalSec = Math.floor(t.time_ms / 1000);
          const mins = String(Math.floor(totalSec / 60)).padStart(2, "0");
          const secs = String(totalSec % 60).padStart(2, "0");
          const ms = String(t.time_ms % 1000).padStart(3, "0");
          tcRef.current.textContent = `${mins}:${secs}.${ms}`;
        }
      }
    );
  }, []);

  // Global keyboard shortcuts (Ctrl+K, F11, Esc) + native host drag-drop/shortcut events
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "k") {
        e.preventDefault();
        store.setMenuOpen(false);
        store.setSettingsOpen(false);
        store.setPaletteOpen((prev) => !prev);
      } else if (e.key === "F11") {
        e.preventDefault();
        void store.togglePresenter();
      } else if (e.key === "Escape") {
        if (store.paletteOpen) store.setPaletteOpen(false);
        else if (store.settingsOpen) store.setSettingsOpen(false);
        else if (store.menuOpen) store.setMenuOpen(false);
      }
    };
    window.addEventListener("keydown", onKeyDown);

    const unsubShortcut = rpcBridge.subscribeTelemetry<{ key: string }>(
      "shortcut.triggered",
      (ev) => {
        if (ev.key === "Ctrl+K") {
          store.setMenuOpen(false);
          store.setSettingsOpen(false);
          store.setPaletteOpen((prev) => !prev);
        }
      }
    );

    const unsubDrop = rpcBridge.subscribeTelemetry<FileDroppedEvent>(
      "host.fileDropped",
      (ev) => {
        if (!ev.primaryPath) return;
        if (ev.kind === "project") {
          void store.openProjectByPath(ev.primaryPath);
        } else if (ev.kind === "video") {
          void store.importVideoByPath(ev.primaryPath);
        } else {
          store.pushToast("Unsupported file type dropped", "warning");
        }
      }
    );

    return () => {
      window.removeEventListener("keydown", onKeyDown);
      unsubShortcut();
      unsubDrop();
    };
  }, [store]);

  const resolvedTheme: "dark" | "light" =
    store.settings.theme === "light" ? "light" : "dark";

  return (
    <I18nProvider
      language={store.settings.ui_language}
      onLanguageChange={(lang) =>
        void store.saveSettingsPatch({ ui_language: lang })
      }
    >
      <div className="flex h-full w-full flex-col bg-transparent">
        <StudioHeader
          workspace={store.workspace}
          onSelectWorkspace={store.setWorkspace}
          activeProject={store.activeProject}
          presenter={store.presenter}
          menuOpen={store.menuOpen}
          onToggleMenu={() => store.setMenuOpen((o) => !o)}
          onCloseMenu={() => store.setMenuOpen(false)}
          onOpenPalette={() => {
            store.setMenuOpen(false);
            store.setPaletteOpen(true);
          }}
          onTogglePresenter={() => void store.togglePresenter()}
          onOpenSettings={store.openSettingsAt}
          onOpenDemo3D={() => void store.openDemo3D()}
          onImportVideo={() => void store.importVideoDialog()}
          onOpenProject={() => void store.openProjectDialog()}
          onSaveProject={() =>
            void rpcBridge
              .invoke("project.save")
              .then(() => store.pushToast("Project saved", "success"))
          }
          onCloseProject={() => void store.closeProject()}
          resolvedTheme={resolvedTheme}
        />

        {/* Body: StartScreen OR Workspace Stage */}
        {!store.activeProject ? (
          <StartScreen
            hardwareTier={store.hardwareTier}
            gpuName={store.gpuName}
            viewportMode={store.viewportMode}
            recentProjects={store.recentProjects}
            onOpenDemo3D={() => void store.openDemo3D()}
            onImportVideo={() => void store.importVideoDialog()}
            onOpenProjectDialog={() => void store.openProjectDialog()}
            onOpenRecent={(p) => void store.openProjectByPath(p)}
            onRemoveRecent={(p) => void store.removeRecentProject(p)}
          />
        ) : isVideoWorkspace ? (
          <div className="flex min-h-0 flex-1 bg-transparent">
            {/* Left Phase-1 Rail */}
            <aside className="rl-surface hidden w-60 shrink-0 flex-col border-r p-3 md:flex">
              <div className="text-xs font-bold uppercase tracking-wider">
                {store.workspace === "tagging"
                  ? "Coding Board (Phase 3)"
                  : "3D Telestration Tools"}
              </div>
              <p
                className="mt-2 text-xs"
                style={{ color: "var(--rl-text-secondary)" }}
              >
                Project: <strong>{store.activeProject.name}</strong>
              </p>
              <div
                className="mt-3 rounded-lg p-2.5 text-[11px]"
                style={{
                  backgroundColor: "var(--rl-bg-elevated)",
                  color: "var(--rl-text-muted)",
                }}
              >
                Media: {store.activeProject.mediaName || "None"}
                <br />
                Clips: {store.activeProject.clipCount}
              </div>
              <button
                type="button"
                className="rl-btn mt-auto"
                onClick={() =>
                  void rpcBridge.invoke("viewport.toggleTestPattern")
                }
              >
                Switch GL Test Pattern
              </button>
            </aside>

            {/* Transparent Zero-Copy OpenGL 3.3 Cutout Stage */}
            <main className="relative flex-1 bg-transparent">
              <div
                ref={stageRef}
                className="h-full w-full bg-transparent"
                data-tour="viewport-stage"
              />
              <div className="pointer-events-none absolute inset-x-0 bottom-4 flex justify-center px-4">
                <div className="rl-glass pointer-events-auto flex items-center gap-3 rounded-2xl px-4 py-2 text-xs">
                  <span
                    ref={fpsRef}
                    className="tabular-nums font-mono font-semibold"
                  >
                    60.0 FPS
                  </span>
                  <span
                    ref={tcRef}
                    className="tabular-nums font-mono"
                    style={{ color: "var(--rl-text-secondary)" }}
                  >
                    00:00.000
                  </span>
                  <span
                    className="rounded px-2 py-0.5 text-[11px] font-semibold"
                    style={{
                      backgroundColor: "var(--rl-accent-soft)",
                      color: "var(--rl-accent-highlight)",
                    }}
                  >
                    Tier {store.hardwareTier} -{" "}
                    {store.viewportMode === "child_hwnd_fallback"
                      ? "Child-HWND"
                      : "DirectComposition"}
                  </span>
                </div>
              </div>
            </main>
          </div>
        ) : (
          /* Non-video workspaces (Tactics / Report) hide GL cutout cleanly */
          <main className="rl-canvas flex flex-1 flex-col items-center justify-center p-8 text-center">
            <h2 className="text-lg font-bold">
              {store.workspace === "board2d"
                ? "2D Tactical Board Workspace"
                : "PDF Tactical Report Studio"}
            </h2>
            <p
              className="mt-1 max-w-md text-xs"
              style={{ color: "var(--rl-text-secondary)" }}
            >
              Native OpenGL viewport is automatically hidden in non-video
              workspaces to guarantee zero Child-HWND airspace overlap. Full
              interactive panels arrive in Phase 4.
            </p>
          </main>
        )}

        {/* Global Overlays */}
        <CommandPalette
          open={store.paletteOpen}
          onClose={() => store.setPaletteOpen(false)}
          recentProjects={store.recentProjects}
          onSelectWorkspace={store.setWorkspace}
          onOpenSettings={store.openSettingsAt}
          onOpenDemo3D={() => void store.openDemo3D()}
          onImportVideo={() => void store.importVideoDialog()}
          onOpenProjectDialog={() => void store.openProjectDialog()}
          onOpenRecent={(p) => void store.openProjectByPath(p)}
          onTogglePresenter={() => void store.togglePresenter()}
        />

        {store.settingsOpen && (
          <Suspense fallback={null}>
            <SettingsModal
              open={store.settingsOpen}
              activeTab={store.settingsTab}
              onChangeTab={store.setSettingsTab}
              onClose={() => store.setSettingsOpen(false)}
              settings={store.settings}
              hardwareTier={store.hardwareTier}
              gpuName={store.gpuName}
              vramMb={store.vramMb}
              ramMb={store.ramMb}
              webview2Version={store.webview2Version}
              onSavePatch={store.saveSettingsPatch}
              onResetTab={store.resetSettingsTab}
              onPushToast={store.pushToast}
            />
          </Suspense>
        )}

        <GuidedTour
          tour={store.settings.guided_tour}
          spotlightSelector={store.spotlightSelector}
          onUpdateTour={(nextTour) =>
            void store.saveSettingsPatch({ guided_tour: nextTour })
          }
          onSpotlight={store.setSpotlightSelector}
        />

        <ToastStack toasts={store.toasts} onDismiss={store.dismissToast} />
      </div>
    </I18nProvider>
  );
}

export default App;
