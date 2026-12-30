import { useEffect, useMemo, useState } from "react";
import type { CodingBoardButton, CodingBoardState } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

export interface CodingBoardPanelProps {
  board: CodingBoardState;
  hasActiveProject: boolean;
  onSelectPreset: (presetName: "Pro_Tactical" | "Simple_Youth") => void;
  onUpdateRoll: (preSec: number, postSec: number) => void;
  onTriggerButton: (buttonId: string) => void;
  onImportXml: () => void;
  onExportXml: () => void;
  onExportCsv: () => void;
}

export function CodingBoardPanel({
  board,
  hasActiveProject,
  onSelectPreset,
  onUpdateRoll,
  onTriggerButton,
  onImportXml,
  onExportXml,
  onExportCsv,
}: CodingBoardPanelProps) {
  const { t } = useI18n();
  const [rollOpen, setRollOpen] = useState(false);
  const [preSec, setPreSec] = useState(Math.round((board.preRollMs || 4000) / 1000));
  const [postSec, setPostSec] = useState(Math.round((board.postRollMs || 6000) / 1000));
  const [flashingId, setFlashingId] = useState<string | null>(null);

  useEffect(() => {
    setPreSec(Math.round((board.preRollMs || 4000) / 1000));
    setPostSec(Math.round((board.postRollMs || 6000) / 1000));
  }, [board.preRollMs, board.postRollMs]);

  const isYouthPreset =
    board.templateId.toLowerCase().includes("youth") ||
    board.name.toLowerCase().includes("youth");

  const pendingMap = useMemo(() => {
    const map = new Map<string, number>();
    for (const p of board.pendingClips ?? []) {
      map.set(p.buttonId, p.startMs);
    }
    return map;
  }, [board.pendingClips]);

  const groupedButtons = useMemo(() => {
    const groups = new Map<string, CodingBoardButton[]>();
    for (const phase of board.phaseSortOrder ?? []) {
      groups.set(phase, []);
    }
    const sorted = [...(board.buttons ?? [])].sort((a, b) => a.sortOrder - b.sortOrder);
    for (const btn of sorted) {
      const grp = btn.groupName || "General";
      if (!groups.has(grp)) groups.set(grp, []);
      groups.get(grp)!.push(btn);
    }
    return Array.from(groups.entries()).filter(([, list]) => list.length > 0);
  }, [board.buttons, board.phaseSortOrder]);

  const triggerWithFlash = (btnId: string) => {
    setFlashingId(btnId);
    window.setTimeout(() => {
      setFlashingId((cur) => (cur === btnId ? null : cur));
    }, 240);
    onTriggerButton(btnId);
  };

  // Global keyboard hotkeys inside Tagging workspace (outside text inputs)
  useEffect(() => {
    if (!hasActiveProject) return;
    const onKeyDown = (e: KeyboardEvent) => {
      const target = e.target as HTMLElement | null;
      if (
        target &&
        (target.tagName === "INPUT" ||
          target.tagName === "TEXTAREA" ||
          target.tagName === "SELECT" ||
          target.isContentEditable)
      ) {
        return;
      }
      if (e.ctrlKey || e.altKey || e.metaKey) return;
      const keyUpper = e.key.length === 1 ? e.key.toUpperCase() : "";
      if (!keyUpper) return;

      const match = board.buttons.find(
        (b) => b.hotkey && b.hotkey.trim().toUpperCase() === keyUpper
      );
      if (match) {
        e.preventDefault();
        triggerWithFlash(match.id);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  });

  return (
    <aside className="rl-surface flex w-[280px] shrink-0 flex-col border-r">
      {/* Header + Preset Switcher */}
      <div
        className="flex flex-col gap-2 border-b p-3"
        style={{ borderColor: "var(--rl-border-subtle)" }}
      >
        <div className="flex items-center justify-between">
          <span className="text-xs font-bold uppercase tracking-wider">
            {t("tagging.coding_board_title")}
          </span>
          <button
            type="button"
            className={`rl-btn px-2 py-1 text-[11px] ${rollOpen ? "rl-btn-primary" : "rl-btn-ghost"}`}
            onClick={() => setRollOpen((v) => !v)}
            title={`${t("tagging.pre_roll")} / ${t("tagging.post_roll")}`}
          >
            <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <line x1="4" y1="21" x2="4" y2="14" />
              <line x1="4" y1="10" x2="4" y2="3" />
              <line x1="12" y1="21" x2="12" y2="12" />
              <line x1="12" y1="8" x2="12" y2="3" />
              <line x1="20" y1="21" x2="20" y2="16" />
              <line x1="20" y1="12" x2="20" y2="3" />
            </svg>
            <span className="tabular-nums">
              -{preSec}s / +{postSec}s
            </span>
          </button>
        </div>

        {/* Preset Switcher Pills */}
        <div
          className="grid grid-cols-2 gap-1 rounded-lg p-1"
          style={{ backgroundColor: "var(--rl-bg-elevated)" }}
        >
          <button
            type="button"
            className={`rounded-md px-2 py-1 text-[11px] font-semibold transition-colors ${
              !isYouthPreset ? "text-white" : ""
            }`}
            style={
              !isYouthPreset
                ? { backgroundColor: "var(--rl-accent)" }
                : { color: "var(--rl-text-secondary)" }
            }
            onClick={() => onSelectPreset("Pro_Tactical")}
          >
            {t("tagging.template_pro")}
          </button>
          <button
            type="button"
            className={`rounded-md px-2 py-1 text-[11px] font-semibold transition-colors ${
              isYouthPreset ? "text-white" : ""
            }`}
            style={
              isYouthPreset
                ? { backgroundColor: "var(--rl-accent)" }
                : { color: "var(--rl-text-secondary)" }
            }
            onClick={() => onSelectPreset("Simple_Youth")}
          >
            {t("tagging.template_youth")}
          </button>
        </div>

        {/* Pre/Post-Roll Popover */}
        {rollOpen && (
          <div
            className="flex flex-col gap-2 rounded-lg border p-2.5 text-xs"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              borderColor: "var(--rl-border-strong)",
            }}
          >
            <div className="flex items-center justify-between gap-2">
              <label className="text-[11px]" style={{ color: "var(--rl-text-secondary)" }}>
                {t("tagging.pre_roll")} (s)
              </label>
              <input
                type="number"
                min={0}
                max={30}
                value={preSec}
                onChange={(e) => setPreSec(Math.max(0, Math.min(30, Number(e.target.value))))}
                className="w-16 rounded border px-2 py-0.5 text-right font-mono text-xs tabular-nums"
                style={{
                  backgroundColor: "var(--rl-bg-surface)",
                  borderColor: "var(--rl-border-subtle)",
                }}
              />
            </div>
            <div className="flex items-center justify-between gap-2">
              <label className="text-[11px]" style={{ color: "var(--rl-text-secondary)" }}>
                {t("tagging.post_roll")} (s)
              </label>
              <input
                type="number"
                min={0}
                max={30}
                value={postSec}
                onChange={(e) => setPostSec(Math.max(0, Math.min(30, Number(e.target.value))))}
                className="w-16 rounded border px-2 py-0.5 text-right font-mono text-xs tabular-nums"
                style={{
                  backgroundColor: "var(--rl-bg-surface)",
                  borderColor: "var(--rl-border-subtle)",
                }}
              />
            </div>
            <button
              type="button"
              className="rl-btn rl-btn-primary w-full py-1 text-[11px]"
              onClick={() => {
                onUpdateRoll(preSec, postSec);
                setRollOpen(false);
              }}
            >
              {t("common.apply")}
            </button>
          </div>
        )}

        {/* Active Live-Toggle Recording Indicator */}
        {board.pendingClips.length > 0 && (
          <div
            className="flex items-center gap-2 rounded-lg px-2.5 py-1.5 text-[11px] font-semibold"
            style={{
              backgroundColor: "rgba(239, 68, 68, 0.16)",
              color: "var(--rl-status-err)",
            }}
          >
            <span className="h-2 w-2 animate-pulse rounded-full bg-red-500" />
            <span>
              {t("tagging.recording_live")}: {board.pendingClips.map((p) => p.label).join(", ")}
            </span>
          </div>
        )}
      </div>

      {/* Grouped Phase Coding Buttons */}
      <div className="flex-1 space-y-3 overflow-y-auto p-3">
        {groupedButtons.map(([groupName, buttons]) => (
          <div key={groupName} className="space-y-1.5">
            <div
              className="text-[10px] font-bold uppercase tracking-wider"
              style={{ color: "var(--rl-text-muted)" }}
            >
              {groupName}
            </div>
            <div className="grid grid-cols-2 gap-1.5">
              {buttons.map((btn) => {
                const isFlashing = flashingId === btn.id;
                const isRecording = pendingMap.has(btn.id);
                return (
                  <button
                    key={btn.id}
                    type="button"
                    onClick={() => triggerWithFlash(btn.id)}
                    className={`group relative flex flex-col items-start justify-between rounded-lg border p-2 text-left transition-transform duration-100 active:scale-95 ${
                      isFlashing ? "scale-[0.97] ring-2 ring-[var(--rl-accent-highlight)]" : ""
                    }`}
                    style={{
                      backgroundColor: isFlashing
                        ? "var(--rl-accent-soft)"
                        : "var(--rl-bg-elevated)",
                      borderColor: isRecording
                        ? "var(--rl-status-err)"
                        : "var(--rl-border-subtle)",
                      borderLeftWidth: "3px",
                      borderLeftColor: btn.colorHex || "var(--rl-accent)",
                    }}
                  >
                    <div className="flex w-full items-center justify-between gap-1">
                      <span className="truncate text-xs font-semibold">{btn.label}</span>
                      {btn.hotkey && (
                        <kbd
                          className="shrink-0 rounded px-1.5 py-0.5 font-mono text-[10px] font-bold"
                          style={{
                            backgroundColor: "var(--rl-bg-surface)",
                            border: "1px solid var(--rl-border-strong)",
                            color: "var(--rl-text-secondary)",
                          }}
                        >
                          {btn.hotkey}
                        </kbd>
                      )}
                    </div>
                    {isRecording && (
                      <span className="mt-1 flex items-center gap-1 text-[10px] font-semibold text-red-400">
                        <span className="h-1.5 w-1.5 animate-pulse rounded-full bg-red-500" />
                        REC
                      </span>
                    )}
                  </button>
                );
              })}
            </div>
          </div>
        ))}
      </div>

      {/* XML / CSV Interchange Footer */}
      <div
        className="flex items-center gap-1.5 border-t p-2.5"
        style={{ borderColor: "var(--rl-border-subtle)" }}
      >
        <button
          type="button"
          className="rl-btn flex-1 px-2 py-1 text-[11px]"
          onClick={onImportXml}
          title="Import Sportscode XML"
        >
          <span>Import XML</span>
        </button>
        <button
          type="button"
          className="rl-btn flex-1 px-2 py-1 text-[11px]"
          onClick={onExportXml}
          title={t("tagging.export_all_xml")}
        >
          <span>Export XML</span>
        </button>
        <button
          type="button"
          className="rl-btn flex-1 px-2 py-1 text-[11px]"
          onClick={onExportCsv}
          title={t("tagging.export_all_csv")}
        >
          <span>CSV</span>
        </button>
      </div>
    </aside>
  );
}
