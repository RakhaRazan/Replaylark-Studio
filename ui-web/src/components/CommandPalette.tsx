import { useEffect, useMemo, useRef, useState } from "react";
import type { RecentProjectItem } from "../bridge/rpc";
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
  const [query, setQuery] = useState("");
  const [selectedIdx, setSelectedIdx] = useState(0);
  const inputRef = useRef<HTMLInputElement | null>(null);

  const commands = useMemo<PaletteCommand[]>(() => {
    const base: PaletteCommand[] = [
      {
        id: "ws-tagging",
        group: "Workspaces",
        label: "Switch to Tagging Workspace",
        hint: "1",
        run: () => onSelectWorkspace("tagging"),
      },
      {
        id: "ws-editor",
        group: "Workspaces",
        label: "Switch to Editor & 3D Telestration",
        hint: "2",
        run: () => onSelectWorkspace("editor"),
      },
      {
        id: "ws-board2d",
        group: "Workspaces",
        label: "Switch to 2D Tactical Board",
        hint: "3",
        run: () => onSelectWorkspace("board2d"),
      },
      {
        id: "ws-report",
        group: "Workspaces",
        label: "Switch to PDF Report Studio",
        hint: "4",
        run: () => onSelectWorkspace("report"),
      },
      {
        id: "act-demo",
        group: "Studio Actions",
        label: "Try Interactive 3D Tactical Demo",
        run: onOpenDemo3D,
      },
      {
        id: "act-import",
        group: "Studio Actions",
        label: "Import Match Video...",
        hint: "Ctrl+I",
        run: onImportVideo,
      },
      {
        id: "act-open",
        group: "Studio Actions",
        label: "Open Project (.db)...",
        hint: "Ctrl+O",
        run: onOpenProjectDialog,
      },
      {
        id: "act-f11",
        group: "Studio Actions",
        label: "Toggle Dual-Screen Presenter",
        hint: "F11",
        run: onTogglePresenter,
      },
      {
        id: "set-appearance",
        group: "Settings",
        label: "Settings: Appearance & Theme",
        run: () => onOpenSettings("appearance"),
      },
      {
        id: "set-language",
        group: "Settings",
        label: "Settings: Language (13 Locales)",
        run: () => onOpenSettings("language"),
      },
      {
        id: "set-hardware",
        group: "Settings",
        label: "Settings: Hardware & Dual-Screen",
        run: () => onOpenSettings("hardware"),
      },
      {
        id: "set-tracking",
        group: "Settings",
        label: "Settings: Tracking & 3D Calibration",
        run: () => onOpenSettings("tracking"),
      },
      {
        id: "set-shortcuts",
        group: "Settings",
        label: "Settings: Keyboard Shortcuts",
        run: () => onOpenSettings("shortcuts"),
      },
      {
        id: "set-storage",
        group: "Settings",
        label: "Settings: Storage & Auto-Proxy Cache",
        run: () => onOpenSettings("storage"),
      },
      {
        id: "set-diagnostics",
        group: "Settings",
        label: "Settings: Diagnostics & System Test",
        run: () => onOpenSettings("diagnostics"),
      },
    ];

    for (const rp of recentProjects.slice(0, 6)) {
      base.push({
        id: `recent-${rp.path}`,
        group: "Recent Projects",
        label: `Open Project: ${rp.name}`,
        hint: rp.dbExists ? "Ready" : "Missing",
        run: () => onOpenRecent(rp.path),
      });
    }
    return base;
  }, [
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
    if (open) {
      setQuery("");
      setSelectedIdx(0);
      window.setTimeout(() => inputRef.current?.focus(), 0);
    }
  }, [open]);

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
      <div className="rl-glass w-full max-w-xl overflow-hidden rounded-2xl">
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
            placeholder="Type a workspace, action, setting, or recent project..."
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
              No matching commands found.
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
                    <span
                      className="mr-2 text-[10px] font-semibold uppercase"
                      style={{ color: "var(--rl-accent-highlight)" }}
                    >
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
