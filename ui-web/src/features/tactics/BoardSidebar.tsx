import { useEffect, useState } from "react";
import type {
  Board2dDocumentData,
  Board2dOrientation,
  Board2dPitchType,
  Board2dSummaryItem,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import { FORMATION_PRESETS, type BoardToolId } from "./types";

interface BoardSidebarProps {
  boards: Board2dSummaryItem[];
  activeBoardIndex: number;
  activeBoard: Board2dDocumentData;
  activeTool: BoardToolId;
  addPlayerTeam: "home" | "away";
  onSelectBoard: (index: number) => void;
  onCreateBoard: () => void;
  onDuplicateBoard: () => void;
  onDeleteBoard: () => void;
  onRenameBoard: (title: string) => void;
  onSetPitchConfig: (
    pitchType: Board2dPitchType,
    orientation: Board2dOrientation
  ) => void;
  onApplyFormation: (team: "home" | "away", preset: string) => void;
  onSelectTool: (tool: BoardToolId) => void;
  onChangeAddPlayerTeam: (team: "home" | "away") => void;
}

function ToolIcon({ id }: { id: BoardToolId }) {
  switch (id) {
    case "select":
      return (
        <svg className="h-4 w-4 shrink-0" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.7">
          <path d="M4 3l11 7-5 1.5L8.5 16.5 4 3z" strokeLinejoin="round" />
        </svg>
      );
    case "add_player":
      return (
        <svg className="h-4 w-4 shrink-0" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.7">
          <circle cx="8.5" cy="7" r="3" />
          <path d="M3 16c0-2.6 2.4-4.5 5.5-4.5S14 13.4 14 16" strokeLinecap="round" />
          <path d="M15.5 6v5M13 8.5h5" strokeLinecap="round" />
        </svg>
      );
    case "pass_arrow":
      return (
        <svg className="h-4 w-4 shrink-0" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.8">
          <path d="M4 15L15.5 4.5" strokeLinecap="round" />
          <path d="M10 4.5h5.5V10" strokeLinecap="round" strokeLinejoin="round" />
        </svg>
      );
    case "run_arrow":
      return (
        <svg className="h-4 w-4 shrink-0" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.8">
          <path d="M4 15L15.5 4.5" strokeDasharray="3 2.5" strokeLinecap="round" />
          <path d="M10 4.5h5.5V10" strokeLinecap="round" strokeLinejoin="round" />
        </svg>
      );
    case "zone":
      return (
        <svg className="h-4 w-4 shrink-0" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.7">
          <polygon points="4,6 13,4 16,13 7,16" fill="currentColor" fillOpacity="0.2" strokeLinejoin="round" />
        </svg>
      );
    case "formation_line":
      return (
        <svg className="h-4 w-4 shrink-0" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.7">
          <path d="M3.5 14L8 7.5l4.5 4L16.5 6" strokeLinecap="round" strokeLinejoin="round" />
          <circle cx="3.5" cy="14" r="1.4" fill="currentColor" />
          <circle cx="8" cy="7.5" r="1.4" fill="currentColor" />
          <circle cx="12.5" cy="11.5" r="1.4" fill="currentColor" />
          <circle cx="16.5" cy="6" r="1.4" fill="currentColor" />
        </svg>
      );
    case "text_callout":
      return (
        <svg className="h-4 w-4 shrink-0" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.7">
          <path d="M4 5h12M10 5v11M7 16h6" strokeLinecap="round" />
        </svg>
      );
  }
}

export function BoardSidebar({
  boards,
  activeBoardIndex,
  activeBoard,
  activeTool,
  addPlayerTeam,
  onSelectBoard,
  onCreateBoard,
  onDuplicateBoard,
  onDeleteBoard,
  onRenameBoard,
  onSetPitchConfig,
  onApplyFormation,
  onSelectTool,
  onChangeAddPlayerTeam,
}: BoardSidebarProps) {
  const { t } = useI18n();
  const [titleDraft, setTitleDraft] = useState(activeBoard.title);
  const [homePreset, setHomePreset] = useState("4-3-3");
  const [awayPreset, setAwayPreset] = useState("4-4-2");

  useEffect(() => {
    setTitleDraft(activeBoard.title);
  }, [activeBoard.id, activeBoard.title]);

  const commitTitle = () => {
    const trimmed = titleDraft.trim();
    if (trimmed && trimmed !== activeBoard.title) {
      onRenameBoard(trimmed);
    } else {
      setTitleDraft(activeBoard.title);
    }
  };

  const canDeleteBoard = boards.length > 1;

  const tools: Array<{ id: BoardToolId; label: string; tip: string }> = [
    {
      id: "select",
      label: t("board2d_v2.tool_select"),
      tip: t("tooltips.board2d_select_desc"),
    },
    {
      id: "add_player",
      label: t("board2d_v2.tool_add_player"),
      tip: t("tooltips.board2d_add_player_desc"),
    },
    {
      id: "pass_arrow",
      label: t("board2d_v2.tool_pass_arrow"),
      tip: t("tooltips.board2d_pass_arrow_desc"),
    },
    {
      id: "run_arrow",
      label: t("board2d_v2.tool_run_arrow"),
      tip: t("tooltips.board2d_run_arrow_desc"),
    },
    {
      id: "zone",
      label: t("board2d_v2.tool_zone"),
      tip: t("tooltips.board2d_space_zone_desc"),
    },
    {
      id: "formation_line",
      label: t("board2d_v2.tool_formation_line"),
      tip: t("tooltips.board2d_formation_line_desc"),
    },
    {
      id: "text_callout",
      label: t("board2d_v2.tool_text"),
      tip: t("tooltips.board2d_text_note_desc"),
    },
  ];

  return (
    <aside className="flex h-full w-68 shrink-0 flex-col gap-3 overflow-y-auto border-r border-(--rl-border-subtle) bg-(--rl-bg-surface) p-3">
      {/* Board Documents Card */}
      <section className="flex flex-col gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
        <div className="flex items-center justify-between">
          <span className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
            {t("board2d_v2.documents_title")}
          </span>
          <span className="tabular-nums text-xs text-(--rl-text-muted)">
            {activeBoardIndex + 1}/{boards.length}
          </span>
        </div>

        <select
          aria-label={t("board2d_v2.select_board")}
          className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
          value={activeBoardIndex}
          onChange={(e) => onSelectBoard(Number(e.target.value))}
        >
          {boards.map((b, idx) => (
            <option key={b.id} value={idx}>
              {b.title} ({b.stepCount})
            </option>
          ))}
        </select>

        <input
          type="text"
          aria-label={t("board2d_v2.board_title")}
          className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
          value={titleDraft}
          onChange={(e) => setTitleDraft(e.target.value)}
          onBlur={commitTitle}
          onKeyDown={(e) => {
            if (e.key === "Enter") {
              e.currentTarget.blur();
            }
          }}
          placeholder={t("board2d_v2.board_title_placeholder")}
        />

        <div className="grid grid-cols-3 gap-1.5">
          <button
            type="button"
            className="rl-btn px-2 py-1 text-xs"
            onClick={onCreateBoard}
            title={t("board2d_v2.new_board_tip")}
          >
            {t("board2d_v2.new")}
          </button>
          <button
            type="button"
            className="rl-btn px-2 py-1 text-xs"
            onClick={onDuplicateBoard}
            title={t("board2d_v2.duplicate_board_tip")}
          >
            {t("board2d_v2.duplicate")}
          </button>
          <button
            type="button"
            className="rl-btn px-2 py-1 text-xs disabled:cursor-not-allowed disabled:opacity-45"
            disabled={!canDeleteBoard}
            onClick={onDeleteBoard}
            title={
              canDeleteBoard
                ? t("board2d_v2.delete_board_tip")
                : t("board2d_v2.delete_board_disabled_tip")
            }
          >
            {t("board2d_v2.delete")}
          </button>
        </div>
      </section>

      {/* Pitch & Formations Card */}
      <section className="flex flex-col gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
        <span className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
          {t("board2d_v2.pitch_formations_title")}
        </span>

        <div className="flex flex-col gap-1">
          <label className="text-xs text-(--rl-text-secondary)">
            {t("board2d_v2.pitch_type")}
          </label>
          <select
            className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
            value={activeBoard.pitchType}
            onChange={(e) =>
              onSetPitchConfig(
                e.target.value as Board2dPitchType,
                activeBoard.orientation
              )
            }
            title={t("tooltips.board2d_pitch_mode_desc")}
          >
            <option value="full_11v11">{t("board2d_v2.pitch_full")}</option>
            <option value="half_pitch">{t("board2d_v2.pitch_half")}</option>
            <option value="futsal_40x20">{t("board2d_v2.pitch_futsal")}</option>
            <option value="mini_60x40">{t("board2d_v2.pitch_mini")}</option>
          </select>
        </div>

        <div className="grid grid-cols-2 gap-1.5">
          <button
            type="button"
            className={`rl-btn px-2 py-1 text-xs ${
              activeBoard.orientation === "horizontal" ? "rl-btn-primary" : ""
            }`}
            onClick={() => onSetPitchConfig(activeBoard.pitchType, "horizontal")}
            title={t("tooltips.board2d_orient_desc")}
          >
            {t("board2d_v2.horizontal")}
          </button>
          <button
            type="button"
            className={`rl-btn px-2 py-1 text-xs ${
              activeBoard.orientation === "vertical" ? "rl-btn-primary" : ""
            }`}
            onClick={() => onSetPitchConfig(activeBoard.pitchType, "vertical")}
            title={t("tooltips.board2d_orient_desc")}
          >
            {t("board2d_v2.vertical")}
          </button>
        </div>

        {/* Home Formation */}
        <div className="flex items-center gap-1.5 pt-1">
          <span
            className="h-2.5 w-2.5 shrink-0 rounded-full"
            style={{ backgroundColor: activeBoard.homeColor }}
          />
          <span className="w-11 shrink-0 text-xs font-medium text-(--rl-text-secondary)">
            {t("board2d_v2.home")}
          </span>
          <select
            className="min-w-0 flex-1 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-1 text-xs text-(--rl-text-primary)"
            value={homePreset}
            onChange={(e) => {
              setHomePreset(e.target.value);
              onApplyFormation("home", e.target.value);
            }}
          >
            {FORMATION_PRESETS.map((p) => (
              <option key={p} value={p}>
                {p}
              </option>
            ))}
          </select>
          <button
            type="button"
            className="rl-btn px-2 py-1 text-xs"
            onClick={() => onApplyFormation("home", homePreset)}
            title={t("tooltips.board2d_formation_desc")}
          >
            {t("board2d_v2.apply")}
          </button>
        </div>

        {/* Away Formation */}
        <div className="flex items-center gap-1.5">
          <span
            className="h-2.5 w-2.5 shrink-0 rounded-full"
            style={{ backgroundColor: activeBoard.awayColor }}
          />
          <span className="w-11 shrink-0 text-xs font-medium text-(--rl-text-secondary)">
            {t("board2d_v2.away")}
          </span>
          <select
            className="min-w-0 flex-1 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-1 text-xs text-(--rl-text-primary)"
            value={awayPreset}
            onChange={(e) => {
              setAwayPreset(e.target.value);
              onApplyFormation("away", e.target.value);
            }}
          >
            {FORMATION_PRESETS.map((p) => (
              <option key={p} value={p}>
                {p}
              </option>
            ))}
          </select>
          <button
            type="button"
            className="rl-btn px-2 py-1 text-xs"
            onClick={() => onApplyFormation("away", awayPreset)}
            title={t("tooltips.board2d_formation_desc")}
          >
            {t("board2d_v2.apply")}
          </button>
        </div>
      </section>

      {/* 2-Column Tactical Tool Grid */}
      <section className="flex flex-col gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
        <span className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
          {t("board2d_v2.tools_title")}
        </span>

        <div className="grid grid-cols-2 gap-1.5">
          {tools.map((tool) => {
            const active = activeTool === tool.id;
            return (
              <button
                key={tool.id}
                type="button"
                title={tool.tip}
                onClick={() => onSelectTool(tool.id)}
                className={`flex items-center gap-1.5 rounded-md border px-2 py-2 text-left text-xs font-medium transition-colors ${
                  active
                    ? "border-(--rl-accent) bg-(--rl-accent-soft) text-(--rl-text-primary)"
                    : "border-(--rl-border-subtle) bg-(--rl-bg-surface) text-(--rl-text-secondary) hover:border-(--rl-accent) hover:text-(--rl-text-primary)"
                }`}
              >
                <ToolIcon id={tool.id} />
                <span className="leading-tight">{tool.label}</span>
              </button>
            );
          })}
        </div>

        {activeTool === "add_player" && (
          <div className="mt-1 flex items-center justify-between gap-1.5 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) p-1.5">
            <span className="text-xs text-(--rl-text-secondary)">
              {t("board2d_v2.team")}
            </span>
            <div className="flex gap-1">
              <button
                type="button"
                className={`rounded px-2 py-0.5 text-xs font-semibold ${
                  addPlayerTeam === "home"
                    ? "bg-(--rl-accent) text-white"
                    : "bg-(--rl-bg-elevated) text-(--rl-text-secondary)"
                }`}
                onClick={() => onChangeAddPlayerTeam("home")}
              >
                {t("board2d_v2.home")}
              </button>
              <button
                type="button"
                className={`rounded px-2 py-0.5 text-xs font-semibold ${
                  addPlayerTeam === "away"
                    ? "bg-(--rl-accent) text-white"
                    : "bg-(--rl-bg-elevated) text-(--rl-text-secondary)"
                }`}
                onClick={() => onChangeAddPlayerTeam("away")}
              >
                {t("board2d_v2.away")}
              </button>
            </div>
          </div>
        )}
      </section>
    </aside>
  );
}
