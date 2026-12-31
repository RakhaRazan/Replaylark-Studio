import { useEffect, useMemo, useRef, useState } from "react";
import type { RecentProjectItem } from "../bridge/rpc";
import { useI18n } from "../i18n/useI18n";
import type { SettingsTabId, WorkspaceId } from "../stores/appStore";

export interface PaletteCommand {
  id: string;
  group: string;
  label: string;
  hint?: string;
  run: () => void;
}

interface CommandPaletteProps {
  open: boolean;
  onClose: () => void;
  recentProjects: RecentProjectItem[];
  onSelectWorkspace: (ws: WorkspaceId) => void;
  onOpenSettings: (tab: SettingsTabId) => void;
  onOpenDemo3D: () => void;
  onImportVideo: () => void;
  onOpenProjectDialog: () => void;
  onOpenRecent: (path: string) => void;
  onTogglePresenter: () => void;
}

export function CommandPalette({
  open,
  onClose,
  recentProjects,
  onSelectWorkspace,
  onOpenSettings,
  onOpenDemo3D,
  onImportVideo,
  onOpenProjectDialog,
  onOpenRecent,
  onTogglePresenter,
}: CommandPaletteProps) {
  const { t } = useI18n();
  const [query, setQuery] = useState("");
  const [selectedIdx, setSelectedIdx] = useState(0);
  const inputRef = useRef<HTMLInputElement | null>(null);
  const dialogRef = useRef<HTMLDivElement | null>(null);

  const commands = useMemo<PaletteCommand[]>(() => {
    const wsGroup = t("command_palette.cat_workspaces");
    const actGroup = t("command_palette.cat_actions");
    const setGroup = t("command_palette.cat_settings");
    const recentGroup = t("start_screen.recent_projects");

    const base: PaletteCommand[] = [
      {
        id: "ws-tagging",
        group: wsGroup,
        label: t("workspaces.tagging"),
        hint: "1",
        run: () => onSelectWorkspace("tagging"),
      },
      {
        id: "ws-editor",
        group: wsGroup,
        label: t("workspaces.editor"),
        hint: "2",
        run: () => onSelectWorkspace("editor"),
      },
      {
        id: "ws-board2d",
        group: wsGroup,
        label: t("workspaces.board2d"),
        hint: "3",
        run: () => onSelectWorkspace("board2d"),
      },
      {
        id: "ws-report",
        group: wsGroup,
        label: t("workspaces.report"),
        hint: "4",
        run: () => onSelectWorkspace("report"),
      },
      {
        id: "act-demo",
        group: actGroup,
        label: t("start_screen.try_demo"),
        run: onOpenDemo3D,
      },
      {
        id: "act-import",
        group: actGroup,
        label: t("start_screen.import_video"),
        hint: "Ctrl+I",
        run: onImportVideo,
      },
      {
        id: "act-open",
        group: actGroup,
        label: t("menus.file_open_project"),
        hint: "Ctrl+O",
        run: onOpenProjectDialog,
      },
      {
        id: "act-f11",
        group: actGroup,
        label: t("menus.view_dual_screen"),
        hint: "F11",
        run: onTogglePresenter,
      },
      {
        id: "set-appearance",
        group: setGroup,
        label: t("command_palette.set_appearance"),
        run: () => onOpenSettings("appearance"),
      },
      {
        id: "set-language",
        group: setGroup,
        label: t("command_palette.set_language"),
        run: () => onOpenSettings("language"),
      },
      {
        id: "set-hardware",
        group: setGroup,
        label: t("command_palette.set_hardware"),
        run: () => onOpenSettings("hardware"),
      },
      {
        id: "set-tracking",
        group: setGroup,
        label: t("command_palette.set_tracking"),
        run: () => onOpenSettings("tracking"),
      },
      {
        id: "set-shortcuts",
        group: setGroup,
        label: t("command_palette.set_shortcuts"),
        run: () => onOpenSettings("shortcuts"),
      },
      {
        id: "set-storage",
        group: setGroup,
        label: t("command_palette.set_storage"),
        run: () => onOpenSettings("storage"),
      },
      {
        id: "set-diagnostics",
        group: setGroup,
        label: t("command_palette.set_diagnostics"),
        run: () => onOpenSettings("diagnostics"),
      },
    ];

    for (const rp of recentProjects.slice(0, 6)) {
      base.push({
        id: `recent-${rp.path}`,
        group: recentGroup,
        label: `${t("menus.file_open_project")}: ${rp.name}`,
        hint: rp.dbExists ? t("common.ready") : t("start_screen.missing_short"),
        run: () => onOpenRecent(rp.path),
      });
    }
    return base;
  }, [
    t,
    recentProjects,
    onSelectWorkspace,
    onOpenSettings,
    onOpenDemo3D,
    onImportVideo,
    onOpenProjectDialog,
    onOpenRecent,
    onTogglePresenter,
  ]);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    if (!q) return commands;
    return commands.filter(
      (c) =>
        c.label.toLowerCase().includes(q) || c.group.toLowerCase().includes(q)
    );
  }, [commands, query]);

  useEffect(() => {
    if (!open) return;
    setQuery("");
    setSelectedIdx(0);
    window.setTimeout(() => inputRef.current?.focus(), 0);

    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        e.preventDefault();
        onClose();
        return;
      }
      if (e.key !== "Tab" || !dialogRef.current) return;
      const focusables = dialogRef.current.querySelectorAll<HTMLElement>(
        'input, button:not([disabled]), [tabindex]:not([tabindex="-1"])'
      );
      if (focusables.length === 0) return;
      const first = focusables[0];
      const last = focusables[focusables.length - 1];
      if (e.shiftKey && document.activeElement === first) {
        e.preventDefault();
        last.focus();
      } else if (!e.shiftKey && document.activeElement === last) {
        e.preventDefault();
        first.focus();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [open, onClose]);

  if (!open) return null;

  const activeIdx = Math.min(selectedIdx, Math.max(0, filtered.length - 1));

  return (
    <div
      className="fixed inset-0 z-50 flex items-start justify-center pt-20"
      style={{ backgroundColor: "var(--rl-bg-scrim)" }}
      onMouseDown={(e) => {
        if (e.target === e.currentTarget) onClose();
      }}
    >
      <div
        ref={dialogRef}
        role="dialog"
        aria-modal="true"
        aria-label={t("command_palette.title")}
        className="rl-glass w-full max-w-xl overflow-hidden rounded-2xl"
      >
        <div
          className="flex items-center border-b px-4 py-3"
          style={{ borderColor: "var(--rl-border-subtle)" }}
        >
          <input
            ref={inputRef}
            type="text"
            value={query}
            onChange={(e) => {
              setQuery(e.target.value);
              setSelectedIdx(0);
            }}
            onKeyDown={(e) => {
              if (e.key === "Escape") {
                e.preventDefault();
                onClose();
              } else if (e.key === "ArrowDown") {
                e.preventDefault();
                setSelectedIdx((i) => Math.min(filtered.length - 1, i + 1));
              } else if (e.key === "ArrowUp") {
                e.preventDefault();
                setSelectedIdx((i) => Math.max(0, i - 1));
              } else if (e.key === "Enter" && filtered[activeIdx]) {
                e.preventDefault();
                filtered[activeIdx].run();
                onClose();
              }
            }}
            placeholder={t("command_palette.placeholder")}
            aria-label={t("command_palette.placeholder")}
            className="w-full bg-transparent text-sm outline-none"
            style={{ color: "var(--rl-text-primary)" }}
          />
          <kbd
            className="ml-2 rounded px-1.5 py-0.5 font-mono text-[10px]"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              color: "var(--rl-text-muted)",
            }}
          >
            Esc
          </kbd>
        </div>

        <div className="max-h-80 overflow-y-auto p-2">
          {filtered.length === 0 ? (
            <div
              className="py-6 text-center text-xs"
              style={{ color: "var(--rl-text-muted)" }}
            >
              {t("command_palette.empty_results")}
            </div>
          ) : (
            filtered.map((cmd, idx) => {
              const selected = idx === activeIdx;
              return (
                <button
                  key={cmd.id}
                  type="button"
                  onMouseEnter={() => setSelectedIdx(idx)}
                  onClick={() => {
                    cmd.run();
                    onClose();
                  }}
                  className="flex w-full cursor-pointer items-center justify-between rounded-lg px-3 py-2 text-left text-xs transition-colors"
                  style={{
                    backgroundColor: selected
                      ? "var(--rl-accent-soft)"
                      : "transparent",
                    color: selected
                      ? "var(--rl-text-primary)"
                      : "var(--rl-text-secondary)",
                  }}
                >
                  <div>
                    <span className="mr-2 text-[10px] font-semibold uppercase text-(--rl-accent-text)">
                      {cmd.group}
                    </span>
                    <span className="font-medium">{cmd.label}</span>
                  </div>
                  {cmd.hint && (
                    <kbd
                      className="rounded px-1.5 py-0.5 font-mono text-[10px]"
                      style={{
                        backgroundColor: "var(--rl-bg-elevated)",
                        color: "var(--rl-text-muted)",
                      }}
                    >
                      {cmd.hint}
                    </kbd>
                  )}
                </button>
              );
            })
          )}
        </div>
      </div>
    </div>
  );
}
