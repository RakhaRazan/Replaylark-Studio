import { useEffect, useRef } from "react";
import { useI18n } from "../i18n/useI18n";
import type { ActiveProjectSummary, PresenterState } from "../bridge/rpc";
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
}

const WORKSPACES: Array<{ id: WorkspaceId; i18nKey: string; fallback: string }> = [
  { id: "tagging", i18nKey: "workspaces.tagging", fallback: "Tagging" },
  { id: "editor", i18nKey: "workspaces.editor", fallback: "Editor" },
  { id: "board2d", i18nKey: "workspaces.board2d", fallback: "Tactics" },
  { id: "report", i18nKey: "workspaces.report", fallback: "Report" },
];

export function StudioHeader({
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
}: StudioHeaderProps) {
  const { t } = useI18n();
  const menuRef = useRef<HTMLDivElement | null>(null);
  const activeIdx = Math.max(
    0,
    WORKSPACES.findIndex((w) => w.id === workspace)
  );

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
    <header className="rl-surface relative z-40 flex h-[50px] shrink-0 items-center justify-between border-b px-3">
      {/* Left: Brand Mark + Compact Studio Menu */}
      <div className="flex items-center gap-2" ref={menuRef}>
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
          <span>Menu</span>
        </button>

        {activeProject && (
          <span
            className="hidden max-w-[180px] truncate rounded px-2 py-0.5 text-xs font-medium md:inline-block"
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
          <div className="rl-glass absolute left-3 top-[54px] z-50 w-64 rounded-xl p-2 text-xs">
            <div
              className="px-2 py-1 text-[10px] font-semibold uppercase tracking-wider"
              style={{ color: "var(--rl-text-muted)" }}
            >
              File
            </div>
            <MenuRow
              label="Import Match Video..."
              shortcut="Ctrl+I"
              onClick={() => {
                onCloseMenu();
                onImportVideo();
              }}
            />
            <MenuRow
              label="Open Project..."
              shortcut="Ctrl+O"
              onClick={() => {
                onCloseMenu();
                onOpenProject();
              }}
            />
            <MenuRow
              label="Try Interactive 3D Demo"
              onClick={() => {
                onCloseMenu();
                onOpenDemo3D();
              }}
            />
            {activeProject && (
              <>
                <MenuRow
                  label="Save Project"
                  shortcut="Ctrl+S"
                  onClick={() => {
                    onCloseMenu();
                    onSaveProject();
                  }}
                />
                <MenuRow
                  label="Close Project"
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
              View &amp; Tools
            </div>
            <MenuRow
              label="Command Palette"
              shortcut="Ctrl+K"
              onClick={() => {
                onCloseMenu();
                onOpenPalette();
              }}
            />
            <MenuRow
              label="Toggle Dual-Screen"
              shortcut="F11"
              onClick={() => {
                onCloseMenu();
                onTogglePresenter();
              }}
            />
            <MenuRow
              label="Studio Settings"
              shortcut="Ctrl+,"
              onClick={() => {
                onCloseMenu();
                onOpenSettings("appearance");
              }}
            />
            <MenuRow
              label="System Diagnostics"
              onClick={() => {
                onCloseMenu();
                onOpenSettings("diagnostics");
              }}
            />
          </div>
        )}
      </div>

      {/* Center: Animated Sliding Segmented Workspace Switcher */}
      <nav
        aria-label="Workspaces"
        className="relative grid grid-cols-4 rounded-lg p-1"
        style={{
          backgroundColor: "var(--rl-bg-elevated)",
          border: "1px solid var(--rl-border-subtle)",
          width: "340px",
        }}
        data-tour="workspace-switcher"
      >
        <div
          aria-hidden="true"
          className="pointer-events-none absolute bottom-1 left-1 top-1 rounded-md"
          style={{
            width: "calc(25% - 2px)",
            backgroundColor: "var(--rl-accent)",
            transform: `translateX(${activeIdx * 100}%)`,
            transition: "transform var(--rl-transition-spring)",
          }}
        />
        {WORKSPACES.map((ws) => {
          const isActive = ws.id === workspace;
          const label = t(ws.i18nKey);
          return (
            <button
              key={ws.id}
              type="button"
              onClick={() => onSelectWorkspace(ws.id)}
              className="relative z-10 cursor-pointer rounded-md py-1 text-center text-xs font-semibold transition-colors"
              style={{
                color: isActive ? "#ffffff" : "var(--rl-text-secondary)",
              }}
            >
              {label || ws.fallback}
            </button>
          );
        })}
      </nav>

      {/* Right: Ctrl+K Pill, Dual-Screen F11, Settings */}
      <div className="flex items-center gap-2">
        <button
          type="button"
          className="rl-btn"
          onClick={onOpenPalette}
          data-tour="command-palette"
          title="Open Command Palette (Ctrl+K)"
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
            Search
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
          title="Toggle Dual-Screen Clean Feed (F11)"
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
          title="Studio Settings"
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
      </div>
    </header>
  );
}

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
      className="flex w-full cursor-pointer items-center justify-between rounded-md px-2.5 py-1.5 text-left transition-colors hover:bg-[var(--rl-bg-hover)]"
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
