import { useEffect, useState } from "react";
import type {
  Board2dDocumentData,
  Board2dGraphic,
  Board2dToken,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import {
  TEAM_COLOR_SWATCHES,
  TURF_GRAPHIC_SWATCHES,
  type BoardSelection,
} from "./types";

interface BoardInspectorProps {
  activeBoard: Board2dDocumentData;
  activeStepIndex: number;
  selection: BoardSelection;
  selectedToken: Board2dToken | null;
  selectedGraphic: Board2dGraphic | null;
  exportProgress: { kind: "mp4" | "png"; progress: number } | null;
  onUpdateToken: (
    tokenId: string,
    patch: {
      number?: string;
      label?: string;
      color?: string;
      hasBall?: boolean;
    }
  ) => void;
  onDeleteToken: (tokenId: string) => void;
  onUpdateGraphic: (
    graphicId: string,
    patch: {
      color?: string;
      dashed?: boolean;
      curved?: boolean;
      text?: string;
    }
  ) => void;
  onDeleteGraphic: (graphicId: string) => void;
  onInsertIntoTimeline: () => void;
  onCaptureForReport: () => void;
  onExportMp4: () => void;
  onExportPng: () => void;
}

export function BoardInspector({
  activeBoard,
  activeStepIndex,
  selection,
  selectedToken,
  selectedGraphic,
  exportProgress,
  onUpdateToken,
  onDeleteToken,
  onUpdateGraphic,
  onDeleteGraphic,
  onInsertIntoTimeline,
  onCaptureForReport,
  onExportMp4,
  onExportPng,
}: BoardInspectorProps) {
  const { t } = useI18n();
  const [numDraft, setNumDraft] = useState("");
  const [labelDraft, setLabelDraft] = useState("");
  const [textDraft, setTextDraft] = useState("");

  useEffect(() => {
    if (selectedToken) {
      setNumDraft(selectedToken.number);
      setLabelDraft(selectedToken.label);
    }
  }, [selectedToken]);

  useEffect(() => {
    if (selectedGraphic) {
      setTextDraft(selectedGraphic.text);
    }
  }, [selectedGraphic]);

  const activeStep = activeBoard.steps[activeStepIndex];
  const isArrow =
    selectedGraphic?.kind === "pass_arrow" ||
    selectedGraphic?.kind === "run_arrow";

  return (
    <aside className="flex h-full w-70 shrink-0 flex-col justify-between overflow-y-auto border-l border-(--rl-border-subtle) bg-(--rl-bg-surface) p-3">
      <div className="flex flex-col gap-3">
        <div className="flex items-center justify-between">
          <h3 className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
            {t("board2d_v2.inspector_title")}
          </h3>
          <span className="tabular-nums text-xs text-(--rl-text-muted)">
            {t("board2d_v2.step_label")} {activeStepIndex + 1}
          </span>
        </div>

        {selectedToken ? (
          <section className="flex flex-col gap-2.5 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
            <div className="flex items-center justify-between">
              <span className="text-xs font-semibold text-(--rl-text-primary)">
                {selectedToken.team === "home"
                  ? t("board2d_v2.home_player")
                  : t("board2d_v2.away_player")}
              </span>
              <span className="tabular-nums text-xs text-(--rl-text-muted)">
                #{selectedToken.number}
              </span>
            </div>

            <div className="grid grid-cols-3 gap-2">
              <div className="flex flex-col gap-1">
                <label className="text-xs text-(--rl-text-secondary)">
                  {t("board2d_v2.jersey_number")}
                </label>
                <input
                  type="text"
                  maxLength={3}
                  className="tabular-nums w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                  value={numDraft}
                  onChange={(e) => setNumDraft(e.target.value)}
                  onBlur={() =>
                    onUpdateToken(selectedToken.id, { number: numDraft.trim() || "1" })
                  }
                  onKeyDown={(e) => {
                    if (e.key === "Enter") e.currentTarget.blur();
                  }}
                />
              </div>
              <div className="col-span-2 flex flex-col gap-1">
                <label className="text-xs text-(--rl-text-secondary)">
                  {t("board2d_v2.player_role")}
                </label>
                <input
                  type="text"
                  maxLength={18}
                  className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                  value={labelDraft}
                  onChange={(e) => setLabelDraft(e.target.value)}
                  onBlur={() =>
                    onUpdateToken(selectedToken.id, { label: labelDraft.trim() })
                  }
                  onKeyDown={(e) => {
                    if (e.key === "Enter") e.currentTarget.blur();
                  }}
                  placeholder="CM / Striker"
                />
              </div>
            </div>

            <div className="flex flex-col gap-1.5">
              <span className="text-xs text-(--rl-text-secondary)">
                {t("board2d_v2.team_color")}
              </span>
              <div className="flex items-center gap-1.5">
                {TEAM_COLOR_SWATCHES.map((hex) => (
                  <button
                    key={hex}
                    type="button"
                    aria-label={hex}
                    onClick={() => onUpdateToken(selectedToken.id, { color: hex })}
                    className={`h-6 w-6 rounded-full border-2 transition-transform hover:scale-110 ${
                      selectedToken.color.toLowerCase() === hex.toLowerCase()
                        ? "border-(--rl-accent) ring-2 ring-(--rl-accent)"
                        : "border-white/30"
                    }`}
                    style={{ backgroundColor: hex }}
                  />
                ))}
              </div>
            </div>

            <label className="flex cursor-pointer items-center justify-between rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2.5 py-1.5 text-xs">
              <span className="text-(--rl-text-primary)">
                {t("board2d_v2.attach_ball")}
              </span>
              <input
                type="checkbox"
                className="accent-(--rl-accent) h-3.5 w-3.5"
                checked={selectedToken.hasBall}
                onChange={(e) =>
                  onUpdateToken(selectedToken.id, { hasBall: e.target.checked })
                }
              />
            </label>

            <button
              type="button"
              className="rl-btn w-full justify-center text-xs text-red-400 hover:border-red-400"
              onClick={() => onDeleteToken(selectedToken.id)}
            >
              {t("board2d_v2.delete_player")}
            </button>
          </section>
        ) : selectedGraphic ? (
          <section className="flex flex-col gap-2.5 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
            <div className="flex items-center justify-between">
              <span className="text-xs font-semibold text-(--rl-text-primary)">
                {t("board2d_v2.selected_graphic")}
              </span>
              <span className="rounded bg-(--rl-bg-surface) px-1.5 py-0.5 text-xs text-(--rl-text-muted)">
                {selectedGraphic.kind.replace("_", " ")}
              </span>
            </div>

            <div className="flex flex-col gap-1.5">
              <span className="text-xs text-(--rl-text-secondary)">
                {t("board2d_v2.graphic_color")}
              </span>
              <div className="flex items-center gap-1.5">
                {TURF_GRAPHIC_SWATCHES.map((hex) => (
                  <button
                    key={hex}
                    type="button"
                    aria-label={hex}
                    onClick={() => onUpdateGraphic(selectedGraphic.id, { color: hex })}
                    className={`h-6 w-6 rounded-full border-2 transition-transform hover:scale-110 ${
                      selectedGraphic.color.toLowerCase() === hex.toLowerCase()
                        ? "border-(--rl-accent) ring-2 ring-(--rl-accent)"
                        : "border-white/30"
                    }`}
                    style={{ backgroundColor: hex }}
                  />
                ))}
              </div>
            </div>

            {isArrow && (
              <div className="grid grid-cols-2 gap-1.5">
                <label className="flex cursor-pointer items-center justify-between rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs">
                  <span>{t("board2d_v2.dashed")}</span>
                  <input
                    type="checkbox"
                    className="accent-(--rl-accent) h-3.5 w-3.5"
                    checked={selectedGraphic.dashed}
                    onChange={(e) =>
                      onUpdateGraphic(selectedGraphic.id, { dashed: e.target.checked })
                    }
                  />
                </label>
                <label className="flex cursor-pointer items-center justify-between rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs">
                  <span>{t("board2d_v2.curved")}</span>
                  <input
                    type="checkbox"
                    className="accent-(--rl-accent) h-3.5 w-3.5"
                    checked={selectedGraphic.curved}
                    onChange={(e) =>
                      onUpdateGraphic(selectedGraphic.id, { curved: e.target.checked })
                    }
                  />
                </label>
              </div>
            )}

            <div className="flex flex-col gap-1">
              <label className="text-xs text-(--rl-text-secondary)">
                {t("board2d_v2.graphic_text")}
              </label>
              <input
                type="text"
                className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                value={textDraft}
                onChange={(e) => setTextDraft(e.target.value)}
                onBlur={() =>
                  onUpdateGraphic(selectedGraphic.id, { text: textDraft })
                }
                onKeyDown={(e) => {
                  if (e.key === "Enter") e.currentTarget.blur();
                }}
                placeholder={t("board2d_v2.note_placeholder")}
              />
            </div>

            <button
              type="button"
              className="rl-btn w-full justify-center text-xs text-red-400 hover:border-red-400"
              onClick={() => onDeleteGraphic(selectedGraphic.id)}
            >
              {t("board2d_v2.delete_graphic")}
            </button>
          </section>
        ) : (
          <section className="flex flex-col gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-3 text-xs text-(--rl-text-secondary)">
            <p className="font-medium text-(--rl-text-primary)">
              {selection.type === "ball"
                ? t("board2d_v2.ball_selected")
                : t("board2d_v2.no_selection_title")}
            </p>
            <p className="leading-relaxed">
              {t("board2d_v2.no_selection_hint")}
            </p>
            <div className="mt-1 grid grid-cols-2 gap-1.5 border-t border-(--rl-border-subtle) pt-2 text-xs">
              <div className="flex flex-col">
                <span className="text-(--rl-text-muted)">
                  {t("board2d_v2.players_count")}
                </span>
                <span className="tabular-nums font-semibold text-(--rl-text-primary)">
                  {activeStep?.tokens.length ?? 0}
                </span>
              </div>
              <div className="flex flex-col">
                <span className="text-(--rl-text-muted)">
                  {t("board2d_v2.total_duration")}
                </span>
                <span className="tabular-nums font-semibold text-(--rl-text-primary)">
                  {(activeBoard.totalDurationMs / 1000).toFixed(1)} s
                </span>
              </div>
            </div>
          </section>
        )}
      </div>

      {/* Bottom Publish & Export Section */}
      <section className="mt-3 flex flex-col gap-2 border-t border-(--rl-border-subtle) pt-3">
        <span className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
          {t("board2d_v2.publish_export_title")}
        </span>

        <button
          type="button"
          className="rl-btn rl-btn-primary w-full justify-center py-2 text-xs"
          onClick={onInsertIntoTimeline}
          title={t("tooltips.board2d_insert_timeline_desc")}
        >
          {t("board2d_v2.insert_timeline")}
        </button>

        <button
          type="button"
          className="rl-btn w-full justify-center py-1.5 text-xs"
          onClick={onCaptureForReport}
          title={t("board2d_v2.capture_report_tip")}
        >
          {t("board2d_v2.add_to_report")}
        </button>

        <div className="grid grid-cols-2 gap-1.5">
          <button
            type="button"
            className="rl-btn justify-center px-2 py-1.5 text-xs"
            disabled={Boolean(exportProgress)}
            onClick={onExportMp4}
            title={t("tooltips.board2d_export_mp4_desc")}
          >
            {t("board2d_v2.export_mp4")}
          </button>
          <button
            type="button"
            className="rl-btn justify-center px-2 py-1.5 text-xs"
            disabled={Boolean(exportProgress)}
            onClick={onExportPng}
            title={t("tooltips.board2d_export_png_desc")}
          >
            {t("board2d_v2.export_png")}
          </button>
        </div>

        {exportProgress && (
          <div className="flex flex-col gap-1 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2">
            <div className="flex items-center justify-between text-xs">
              <span className="text-(--rl-text-secondary)">
                {exportProgress.kind === "mp4"
                  ? t("board2d_v2.exporting_mp4")
                  : t("board2d_v2.exporting_png")}
              </span>
              <span className="tabular-nums font-semibold text-(--rl-text-primary)">
                {Math.round(exportProgress.progress * 100)}%
              </span>
            </div>
            <div className="h-1.5 w-full overflow-hidden rounded-full bg-(--rl-bg-surface)">
              <div
                className="h-full rounded-full bg-(--rl-accent) transition-all"
                style={{ width: `${Math.round(exportProgress.progress * 100)}%` }}
              />
            </div>
          </div>
        )}
      </section>
    </aside>
  );
}
