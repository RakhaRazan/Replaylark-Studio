import { memo, useEffect, useRef, useState } from "react";
import { useI18n } from "../i18n/useI18n";
import { rpcBridge, type ActiveProjectSummary, type PresenterState } from "../bridge/rpc";
import { JobsHeaderPill } from "../features/jobs/BackgroundJobsDrawer";
import type { SettingsTabId, WorkspaceId } from "../stores/appStore";

interface StudioHeaderProps {
  workspace: WorkspaceId;
  onSelectWorkspace: (ws: WorkspaceId) => void;
  activeProject: ActiveProjectSummary | null;
  presenter: PresenterState;
  menuOpen: boolean;
  onToggleMenu: () => void;
  onCloseMenu: () => void;
  onOpenPalette: () => void;
  onTogglePresenter: () => void;
  onOpenSettings: (tab?: SettingsTabId) => void;
  onOpenDemo3D: () => void;
  onImportVideo: () => void;
  onOpenProject: () => void;
  onSaveProject: () => void;
  onCloseProject: () => void;
  resolvedTheme: "dark" | "light";
  acquireAirspaceLock?: (id: string) => void;
  releaseAirspaceLock?: (id: string) => void;
}

const WORKSPACES: Array<{
  id: WorkspaceId;
  i18nKey: string;
  shortI18nKey: string;
}> = [
  {
    id: "tagging",
    i18nKey: "workspaces.tagging",
    shortI18nKey: "workspace.short_tagging",
  },
  {
    id: "editor",
    i18nKey: "workspaces.editor",
    shortI18nKey: "workspace.short_editor",
  },
  {
    id: "board2d",
    i18nKey: "workspaces.board2d",
    shortI18nKey: "workspace.short_tactics",
  },
  {
    id: "report",
    i18nKey: "workspaces.report",
    shortI18nKey: "workspace.short_report",
  },
];

export const StudioHeader = memo(function StudioHeader({
  workspace,
  onSelectWorkspace,
  activeProject,
  presenter,
  menuOpen,
  onToggleMenu,
  onCloseMenu,
  onOpenPalette,
  onTogglePresenter,
  onOpenSettings,
  onOpenDemo3D,
  onImportVideo,
  onOpenProject,
  onSaveProject,
  onCloseProject,
  resolvedTheme,
  acquireAirspaceLock,
  releaseAirspaceLock,
}: StudioHeaderProps) {
  const { t } = useI18n();
  const menuRef = useRef<HTMLDivElement | null>(null);
  const [isMaximized, setIsMaximized] = useState(false);
  const activeIdx = Math.max(
    0,
    WORKSPACES.findIndex((w) => w.id === workspace)
  );

  useEffect(() => {
    let mounted = true;
    void rpcBridge
      .invoke<{ maximized?: boolean }>("window.getState")
      .then((res) => {
        if (mounted && typeof res?.maximized === "boolean") {
          setIsMaximized(res.maximized);
        }
      })
      .catch(() => {});

    const unsub = rpcBridge.subscribeTelemetry<{ maximized?: boolean }>(
      "window.stateChanged",
      (ev) => {
        if (typeof ev?.maximized === "boolean") {
          setIsMaximized(ev.maximized);
        }
      }
    );
    return () => {
      mounted = false;
      unsub();
    };
  }, []);

  const isInteractiveTarget = (target: EventTarget | null): boolean => {
    if (!(target instanceof Element)) return false;
    return Boolean(
      target.closest(
        'button, a, input, select, textarea, [role="button"], [data-no-drag]'
      )
    );
  };

  const handleHeaderPointerDown = (e: React.PointerEvent<HTMLElement>) => {
    if (e.button !== 0 || isInteractiveTarget(e.target)) return;
    void rpcBridge.invoke("window.startDrag").catch(() => {});
  };

  const handleHeaderDoubleClick = (e: React.MouseEvent<HTMLElement>) => {
    if (isInteractiveTarget(e.target)) return;
    void rpcBridge
      .invoke<{ maximized?: boolean }>("window.toggleMaximize")
      .then((res) => {
        if (typeof res?.maximized === "boolean") {
          setIsMaximized(res.maximized);
        }
      })
      .catch(() => {});
  };

  useEffect(() => {
    if (!menuOpen) return;
    const onDocClick = (e: MouseEvent) => {
      if (menuRef.current && !menuRef.current.contains(e.target as Node)) {
        onCloseMenu();
      }
    };
    window.addEventListener("mousedown", onDocClick);
    return () => window.removeEventListener("mousedown", onDocClick);
  }, [menuOpen, onCloseMenu]);

  const logoSrc =
    typeof window !== "undefined" &&
    window.location.hostname === "app.replaylark.local"
      ? resolvedTheme === "light"
        ? "https://assets.replaylark.local/logo-mark-light.svg"
        : "https://assets.replaylark.local/logo-mark-dark.svg"
      : null;

  return (
    <header
      onPointerDown={handleHeaderPointerDown}
      onDoubleClick={handleHeaderDoubleClick}
      className="rl-surface relative z-40 grid h-12 shrink-0 select-none grid-cols-[1fr_auto_1fr] items-center gap-2 border-b border-(--rl-border-subtle) pl-3 pr-0"
    >
      {/* Left: Brand Mark + Compact Studio Menu */}
      <div className="flex min-w-0 items-center gap-2 justify-self-start" ref={menuRef}>
        <div className="flex items-center gap-2 pr-1">
          {logoSrc ? (
            <img
              src={logoSrc}
              alt="Replaylark"
              className="h-6 w-auto select-none"
              draggable={false}
            />
          ) : (
            <span className="flex items-center gap-1.5 text-sm font-bold tracking-tight">
              <span
                className="inline-block h-3 w-3 rounded-sm"
                style={{ backgroundColor: "var(--rl-accent)" }}
              />
              replaylark
            </span>
          )}
        </div>

        <button
          type="button"
          className="rl-btn rl-btn-ghost"
          onClick={onToggleMenu}
          aria-expanded={menuOpen}
          data-tour="studio-menu"
        >
          <svg
            width="14"
            height="14"
            viewBox="0 0 24 24"
            fill="none"
            stroke="currentColor"
            strokeWidth="2"
            strokeLinecap="round"
          >
            <line x1="3" y1="6" x2="21" y2="6" />
            <line x1="3" y1="12" x2="21" y2="12" />
            <line x1="3" y1="18" x2="21" y2="18" />
          </svg>
          <span>{t("menus.menu")}</span>
        </button>

        {activeProject && (
          <span
            className="hidden max-w-45 truncate rounded px-2 py-0.5 text-xs font-medium lg:inline-block"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              color: "var(--rl-text-secondary)",
            }}
            title={activeProject.name}
          >
            {activeProject.name}
          </span>
        )}

        {menuOpen && (
          <div className="rl-glass absolute left-3 top-13.5 z-50 w-68 rounded-xl p-2 text-xs">
            <div
              className="px-2 py-1 text-[10px] font-semibold uppercase tracking-wider"
              style={{ color: "var(--rl-text-muted)" }}
            >
              {t("menus.file")}
            </div>
            <MenuRow
              label={t("start_screen.import_video")}
              shortcut="Ctrl+I"
              onClick={() => {
                onCloseMenu();
                onImportVideo();
              }}
            />
            <MenuRow
              label={t("menus.file_open_project")}
              shortcut="Ctrl+O"
              onClick={() => {
                onCloseMenu();
                onOpenProject();
              }}
            />
            <MenuRow
              label={t("start_screen.try_demo")}
              onClick={() => {
                onCloseMenu();
                onOpenDemo3D();
              }}
            />
            {activeProject && (
              <>
                <MenuRow
                  label={t("menus.file_save_project")}
                  shortcut="Ctrl+S"
                  onClick={() => {
                    onCloseMenu();
                    onSaveProject();
                  }}
                />
                <MenuRow
                  label={t("menus.file_close_project")}
                  onClick={() => {
                    onCloseMenu();
                    onCloseProject();
                  }}
                />
              </>
            )}

            <div
              className="my-1.5 border-t"
              style={{ borderColor: "var(--rl-border-subtle)" }}
            />
            <div
              className="px-2 py-1 text-[10px] font-semibold uppercase tracking-wider"
              style={{ color: "var(--rl-text-muted)" }}
            >
              {t("menus.view_tools")}
            </div>
            <MenuRow
              label={t("command_palette.menu_item")}
              shortcut="Ctrl+K"
              onClick={() => {
                onCloseMenu();
                onOpenPalette();
              }}
            />
            <MenuRow
              label={t("menus.view_dual_screen")}
              shortcut="F11"
              onClick={() => {
                onCloseMenu();
                onTogglePresenter();
              }}
            />
            <MenuRow
              label={t("menus.file_settings")}
              shortcut="Ctrl+,"
              onClick={() => {
                onCloseMenu();
                onOpenSettings("appearance");
              }}
            />
            <MenuRow
              label={t("menus.help_diagnostics")}
              onClick={() => {
                onCloseMenu();
                onOpenSettings("diagnostics");
              }}
            />
          </div>
        )}
      </div>

      {/* Center: Dead-Center, Single-Line Elongated Workspace Switcher */}
      <nav
        aria-label="Workspaces"
        className="relative grid grid-cols-4 items-center gap-1 justify-self-center rounded-lg p-1"
        style={{
          backgroundColor: "var(--rl-bg-elevated)",
          border: "1px solid var(--rl-border-subtle)",
        }}
        data-tour="workspace-switcher"
      >
        <div
          aria-hidden="true"
          className="pointer-events-none absolute bottom-1 left-1 top-1 rounded-md"
          style={{
            width: "calc((100% - 8px) / 4)",
            backgroundColor: "var(--rl-accent)",
            transform: `translateX(${activeIdx * 100}%)`,
            transition: "transform var(--rl-transition-spring)",
          }}
        />
        {WORKSPACES.map((ws) => {
          const isActive = ws.id === workspace;
          const fullLabel = t(ws.i18nKey);
          const displayLabel = t(ws.shortI18nKey);
          return (
            <button
              key={ws.id}
              type="button"
              onClick={() => onSelectWorkspace(ws.id)}
              title={fullLabel}
              className="relative z-10 shrink-0 cursor-pointer whitespace-nowrap rounded-md px-4 py-1.5 text-center text-xs leading-none font-semibold transition-colors"
              style={{
                color: isActive ? "#ffffff" : "var(--rl-text-secondary)",
              }}
            >
              {displayLabel}
            </button>
          );
        })}
      </nav>

      {/* Right: Jobs Status Pill, Ctrl+K Pill, Dual-Screen F11, Settings, & Native Window Controls */}
      <div className="flex h-full min-w-0 items-center justify-end gap-2 justify-self-end">
        <JobsHeaderPill
          acquireAirspaceLock={acquireAirspaceLock}
          releaseAirspaceLock={releaseAirspaceLock}
        />

        <button
          type="button"
          className="rl-btn"
          onClick={onOpenPalette}
          data-tour="command-palette"
          title={`${t("command_palette.menu_item")} (Ctrl+K)`}
        >
          <svg
            width="13"
            height="13"
            viewBox="0 0 24 24"
            fill="none"
            stroke="currentColor"
            strokeWidth="2"
          >
            <circle cx="11" cy="11" r="8" />
            <line x1="21" y1="21" x2="16.65" y2="16.65" />
          </svg>
          <span
            className="hidden sm:inline"
            style={{ color: "var(--rl-text-secondary)" }}
          >
            {t("common.search")}
          </span>
          <kbd
            className="rounded px-1.5 py-0.5 font-mono text-[10px]"
            style={{
              backgroundColor: "var(--rl-bg-surface)",
              color: "var(--rl-text-muted)",
            }}
          >
            Ctrl+K
          </kbd>
        </button>

        <button
          type="button"
          className={`rl-btn ${presenter.open ? "rl-btn-primary" : ""}`}
          onClick={onTogglePresenter}
          title={`${t("menus.view_dual_screen")} (F11)`}
          aria-label={t("menus.view_dual_screen")}
        >
          <svg
            width="13"
            height="13"
            viewBox="0 0 24 24"
            fill="none"
            stroke="currentColor"
            strokeWidth="2"
          >
            <rect x="2" y="3" width="20" height="14" rx="2" />
            <line x1="8" y1="21" x2="16" y2="21" />
            <line x1="12" y1="17" x2="12" y2="21" />
          </svg>
          <span className="hidden lg:inline">F11</span>
        </button>

        <button
          type="button"
          className="rl-btn"
          onClick={() => onOpenSettings("appearance")}
          data-tour="settings-btn"
          title={`${t("menus.file_settings")} (Ctrl+,)`}
        >
          <svg
            width="14"
            height="14"
            viewBox="0 0 24 24"
            fill="none"
            stroke="currentColor"
            strokeWidth="2"
          >
            <circle cx="12" cy="12" r="3" />
            <path d="M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 1 1-2.83 2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 1 1-4 0v-.09a1.65 1.65 0 0 0-1-1.51 1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 1 1-2.83-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 1 1 0-4h.09a1.65 1.65 0 0 0 1.51-1 1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 1 1 2.83-2.83l.06.06a1.65 1.65 0 0 0 1.82.33h.01a1.65 1.65 0 0 0 1-1.51V3a2 2 0 1 1 4 0v.09a1.65 1.65 0 0 0 1 1.51h.01a1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 1 1 2.83 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82v.01a1.65 1.65 0 0 0 1.51 1H21a2 2 0 1 1 0 4h-.09a1.65 1.65 0 0 0-1.51 1z" />
          </svg>
          <span className="hidden md:inline">{t("toolbar.settings")}</span>
        </button>

        {/* Subtle divider + native-proportioned Windows Window Controls cluster */}
        <div
          className="ml-1 flex h-full shrink-0 items-center"
          data-no-drag
        >
          <span className="mr-1 h-5 w-px bg-(--rl-border-subtle)" />
          <button
            type="button"
            onClick={() => void rpcBridge.invoke("window.minimize").catch(() => {})}
            title={t("window.minimize")}
            aria-label={t("window.minimize")}
            className="flex h-full w-11 cursor-pointer items-center justify-center text-(--rl-text-secondary) transition-colors hover:bg-(--rl-bg-hover) hover:text-(--rl-text-primary)"
          >
            <svg
              width="12"
              height="12"
              viewBox="0 0 12 12"
              fill="none"
              stroke="currentColor"
              strokeWidth="1.25"
            >
              <line x1="1.5" y1="6" x2="10.5" y2="6" />
            </svg>
          </button>
          <button
            type="button"
            onClick={() =>
              void rpcBridge
                .invoke<{ maximized?: boolean }>("window.toggleMaximize")
                .then((res) => {
                  if (typeof res?.maximized === "boolean") {
                    setIsMaximized(res.maximized);
                  }
                })
                .catch(() => {})
            }
            title={isMaximized ? t("window.restore") : t("window.maximize")}
            aria-label={isMaximized ? t("window.restore") : t("window.maximize")}
            className="flex h-full w-11 cursor-pointer items-center justify-center text-(--rl-text-secondary) transition-colors hover:bg-(--rl-bg-hover) hover:text-(--rl-text-primary)"
          >
            {isMaximized ? (
              <svg
                width="11"
                height="11"
                viewBox="0 0 12 12"
                fill="none"
                stroke="currentColor"
                strokeWidth="1.25"
              >
                <rect x="2" y="3.5" width="6.5" height="6.5" rx="0.5" />
                <path d="M4 3.5V2.2a.5.5 0 0 1 .5-.5h5.3a.5.5 0 0 1 .5.5v5.3a.5.5 0 0 1-.5.5H8.5" />
              </svg>
            ) : (
              <svg
                width="11"
                height="11"
                viewBox="0 0 12 12"
                fill="none"
                stroke="currentColor"
                strokeWidth="1.25"
              >
                <rect x="1.75" y="1.75" width="8.5" height="8.5" rx="0.5" />
              </svg>
            )}
          </button>
          <button
            type="button"
            onClick={() => void rpcBridge.invoke("window.close").catch(() => {})}
            title={t("window.close")}
            aria-label={t("window.close")}
            className="flex h-full w-11 cursor-pointer items-center justify-center text-(--rl-text-secondary) transition-colors hover:bg-[#e81123] hover:text-white"
          >
            <svg
              width="11"
              height="11"
              viewBox="0 0 12 12"
              fill="none"
              stroke="currentColor"
              strokeWidth="1.25"
              strokeLinecap="round"
            >
              <line x1="2" y1="2" x2="10" y2="10" />
              <line x1="10" y1="2" x2="2" y2="10" />
            </svg>
          </button>
        </div>
      </div>
    </header>
  );
});

function MenuRow({
  label,
  shortcut,
  onClick,
}: {
  label: string;
  shortcut?: string;
  onClick: () => void;
}) {
  return (
    <button
      type="button"
      onClick={onClick}
      className="flex w-full cursor-pointer items-center justify-between rounded-md px-2.5 py-1.5 text-left transition-colors hover:bg-(--rl-bg-hover)"
    >
      <span>{label}</span>
      {shortcut && (
        <span
          className="font-mono text-[10px]"
          style={{ color: "var(--rl-text-muted)" }}
        >
          {shortcut}
        </span>
      )}
    </button>
  );
}
