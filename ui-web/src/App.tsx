import { lazy, Suspense, useCallback, useEffect, useMemo, useRef } from "react";
import { createCoalescedInvoker, rpcBridge, type FileDroppedEvent } from "./bridge/rpc";
import { CommandPalette } from "./components/CommandPalette";
import { GuidedTour } from "./components/GuidedTour";
import { StartScreen } from "./components/StartScreen";
import { StudioHeader } from "./components/StudioHeader";
import { ToastStack } from "./components/ToastStack";
import { TaggingWorkspace } from "./features/tagging/TaggingWorkspace";
import { I18nProvider } from "./i18n/useI18n";
import { useAppStore } from "./stores/appStore";

// Lazy-loaded heavy modals & Editor/Tactics/Report workspaces (code-split chunks in ui-web/dist/assets/)
const SettingsModal = lazy(() => import("./components/SettingsModal"));
const EditorWorkspace = lazy(() => import("./features/editor/EditorWorkspace"));
const TacticsWorkspace = lazy(() => import("./features/tactics/TacticsWorkspace"));
const ReportWorkspace = lazy(() => import("./features/report/ReportWorkspace"));

export function App() {
  const store = useAppStore();
  const stageRef = useRef<HTMLDivElement | null>(null);

  const isVideoWorkspace =
    store.workspace === "tagging" || store.workspace === "editor";
  const shouldShowGlViewport =
    Boolean(store.activeProject) &&
    isVideoWorkspace &&
    store.activeAirspaceLocks.length === 0;

  const { acquireAirspaceLock, releaseAirspaceLock } = store;

  // Register global shell overlays with the centralized ref-counted airspace lock
  useEffect(() => {
    if (store.menuOpen) acquireAirspaceLock("menu");
    else releaseAirspaceLock("menu");
    return () => releaseAirspaceLock("menu");
  }, [store.menuOpen, acquireAirspaceLock, releaseAirspaceLock]);

  useEffect(() => {
    if (store.paletteOpen) acquireAirspaceLock("palette");
    else releaseAirspaceLock("palette");
    return () => releaseAirspaceLock("palette");
  }, [store.paletteOpen, acquireAirspaceLock, releaseAirspaceLock]);

  useEffect(() => {
    if (store.settingsOpen) acquireAirspaceLock("settings");
    else releaseAirspaceLock("settings");
    return () => releaseAirspaceLock("settings");
  }, [store.settingsOpen, acquireAirspaceLock, releaseAirspaceLock]);

  // Sole caller of viewport.setVisible across the entire UI (QW-1)
  useEffect(() => {
    void rpcBridge
      .invoke("viewport.setVisible", { visible: shouldShowGlViewport })
      .catch(() => {});
  }, [shouldShowGlViewport]);

  // Latest-wins coalescer for viewport.setRect on ResizeObserver
  const coalescedViewportRect = useMemo(
    () =>
      createCoalescedInvoker(
        (payload: {
          x: number;
          y: number;
          width: number;
          height: number;
          dpr: number;
          clientWidth: number;
          clientHeight: number;
        }) => rpcBridge.invoke("viewport.setRect", payload)
      ),
    []
  );

  // Sync ResizeObserver bounding rect to native GL viewport (coalesced)
  useEffect(() => {
    if (!shouldShowGlViewport) return;
    const el = stageRef.current;
    if (!el) return;

    const sendRect = () => {
      const rect = el.getBoundingClientRect();
      if (rect.width < 2 || rect.height < 2) return;
      const rootRect = document.documentElement.getBoundingClientRect();
      const dpr = window.devicePixelRatio || 1;
      coalescedViewportRect.call({
        x: rect.left,
        y: rect.top,
        width: Math.max(1, rect.width),
        height: Math.max(1, rect.height),
        dpr,
        clientWidth: rootRect.width > 1 ? rootRect.width : window.innerWidth,
        clientHeight: rootRect.height > 1 ? rootRect.height : window.innerHeight,
      });
    };

    sendRect();
    const obs = new ResizeObserver(sendRect);
    obs.observe(el);
    window.addEventListener("resize", sendRect);
    return () => {
      coalescedViewportRect.cancel();
      obs.disconnect();
      window.removeEventListener("resize", sendRect);
    };
  }, [coalescedViewportRect, shouldShowGlViewport, store.workspace]);

  // Stable ref so global keydown + telemetry subscriptions mount ONCE (zero listener churn on toast/state changes)
  const storeRef = useRef(store);
  storeRef.current = store;

  // Global keyboard shortcuts (Ctrl+K, Ctrl+I, Ctrl+O, Ctrl+S, Ctrl+,, F11, Esc) + native host drag-drop/shortcut events
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const s = storeRef.current;
      const target = e.target as HTMLElement | null;
      const inEditable = Boolean(
        target &&
          (target.tagName === "INPUT" ||
            target.tagName === "TEXTAREA" ||
            target.tagName === "SELECT" ||
            target.isContentEditable)
      );

      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "k") {
        e.preventDefault();
        s.setMenuOpen(false);
        s.setSettingsOpen(false);
        s.setPaletteOpen((prev) => !prev);
        return;
      }

      if (e.key === "Escape") {
        if (s.paletteOpen) s.setPaletteOpen(false);
        else if (s.settingsOpen) s.setSettingsOpen(false);
        else if (s.menuOpen) s.setMenuOpen(false);
        return;
      }

      if (inEditable) return;

      if (e.key === "F11") {
        e.preventDefault();
        void s.togglePresenter();
      } else if ((e.ctrlKey || e.metaKey) && !e.altKey) {
        const lower = e.key.toLowerCase();
        if (lower === "i") {
          e.preventDefault();
          void s.importVideoDialog();
        } else if (lower === "o") {
          e.preventDefault();
          void s.openProjectDialog();
        } else if (lower === "s" && s.activeProject) {
          e.preventDefault();
          void s.saveProject();
        } else if (e.key === ",") {
          e.preventDefault();
          if (s.settingsOpen) {
            s.setSettingsOpen(false);
          } else {
            s.openSettingsAt("appearance");
          }
        }
      }
    };
    window.addEventListener("keydown", onKeyDown);

    const unsubShortcut = rpcBridge.subscribeTelemetry<{ key: string }>(
      "shortcut.triggered",
      (ev) => {
        if (ev.key === "Ctrl+K") {
          const s = storeRef.current;
          s.setMenuOpen(false);
          s.setSettingsOpen(false);
          s.setPaletteOpen((prev) => !prev);
        }
      }
    );

    const unsubDrop = rpcBridge.subscribeTelemetry<FileDroppedEvent>(
      "host.fileDropped",
      (ev) => {
        if (!ev.primaryPath) return;
        const s = storeRef.current;
        if (ev.kind === "project") {
          void s.openProjectByPath(ev.primaryPath);
        } else if (ev.kind === "video") {
          void s.importVideoByPath(ev.primaryPath);
        } else {
          s.pushI18nToast("toasts.unsupported_file", "warning");
        }
      }
    );

    return () => {
      window.removeEventListener("keydown", onKeyDown);
      unsubShortcut();
      unsubDrop();
    };
  }, []);

  // Stable header callbacks so StudioHeader (React.memo) does not re-render on toasts or unrelated state
  const handleToggleMenu = useCallback(() => {
    storeRef.current.setMenuOpen((o) => !o);
  }, []);
  const handleCloseMenu = useCallback(() => {
    storeRef.current.setMenuOpen(false);
  }, []);
  const handleOpenPalette = useCallback(() => {
    storeRef.current.setMenuOpen(false);
    storeRef.current.setPaletteOpen(true);
  }, []);
  const handleTogglePresenter = useCallback(() => {
    void storeRef.current.togglePresenter();
  }, []);
  const handleOpenDemo3D = useCallback(() => {
    void storeRef.current.openDemo3D();
  }, []);
  const handleImportVideo = useCallback(() => {
    void storeRef.current.importVideoDialog();
  }, []);
  const handleOpenProject = useCallback(() => {
    void storeRef.current.openProjectDialog();
  }, []);
  const handleSaveProject = useCallback(() => {
    void storeRef.current.saveProject();
  }, []);
  const handleCloseProject = useCallback(() => {
    void storeRef.current.closeProject();
  }, []);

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
          onToggleMenu={handleToggleMenu}
          onCloseMenu={handleCloseMenu}
          onOpenPalette={handleOpenPalette}
          onTogglePresenter={handleTogglePresenter}
          onOpenSettings={store.openSettingsAt}
          onOpenDemo3D={handleOpenDemo3D}
          onImportVideo={handleImportVideo}
          onOpenProject={handleOpenProject}
          onSaveProject={handleSaveProject}
          onCloseProject={handleCloseProject}
          resolvedTheme={store.resolvedTheme}
          acquireAirspaceLock={store.acquireAirspaceLock}
          releaseAirspaceLock={store.releaseAirspaceLock}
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
        ) : store.workspace === "tagging" ? (
          <TaggingWorkspace
            projectId={store.activeProject.id}
            viewportMode={store.viewportMode}
            hardwareTier={store.hardwareTier}
            stageRef={stageRef}
            onSwitchToEditor={() => store.setWorkspace("editor")}
            onPushToast={store.pushToast}
          />
        ) : store.workspace === "editor" ? (
          <Suspense fallback={null}>
            <EditorWorkspace
              projectId={store.activeProject.id}
              viewportMode={store.viewportMode}
              hardwareTier={store.hardwareTier}
              resolvedTheme={store.resolvedTheme}
              lastEditDomain={store.lastEditDomain}
              onSetEditDomain={store.setLastEditDomain}
              acquireAirspaceLock={store.acquireAirspaceLock}
              releaseAirspaceLock={store.releaseAirspaceLock}
              inMs={store.inOutRange.inMs}
              outMs={store.inOutRange.outMs}
              onSetInMs={store.setInPoint}
              onSetOutMs={store.setOutPoint}
              stageRef={stageRef}
              onPushToast={store.pushToast}
            />
          </Suspense>
        ) : store.workspace === "board2d" ? (
          <Suspense fallback={null}>
            <TacticsWorkspace
              projectId={store.activeProject.id}
              onPushToast={store.pushToast}
            />
          </Suspense>
        ) : (
          <Suspense fallback={null}>
            <ReportWorkspace
              projectId={store.activeProject.id}
              onPushToast={store.pushToast}
            />
          </Suspense>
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
          viewportMode={store.viewportMode}
          spotlightSelector={store.spotlightSelector}
          onUpdateTour={(nextTour) =>
            void store.saveSettingsPatch({ guided_tour: nextTour })
          }
          onSpotlight={store.setSpotlightSelector}
        />

        <ToastStack
          toasts={store.toasts}
          viewportMode={store.viewportMode}
          onDismiss={store.dismissToast}
        />
      </div>
    </I18nProvider>
  );
}

export default App;
