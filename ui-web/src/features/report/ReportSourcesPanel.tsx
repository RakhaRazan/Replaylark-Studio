import { useState } from "react";
import type {
  ReportAvailableClip,
  ReportStoryboardItem,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

interface ReportSourcesPanelProps {
  availableClips: ReportAvailableClip[];
  storyboard: ReportStoryboardItem[];
  busyAction: boolean;
  onAddClip: (clipId: string) => void;
  onAddAllClips: () => void;
  onCaptureFrame: () => void;
  onRemoveItem: (itemId: string) => void;
  onMoveItem: (index: number, direction: -1 | 1) => void;
  onUpdateCaption: (itemId: string, caption: string) => void;
  onClearStoryboard: () => void;
}

function formatMs(ms: number): string {
  const totalSec = Math.max(0, Math.floor(ms / 1000));
  const m = Math.floor(totalSec / 60);
  const s = totalSec % 60;
  return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
}

export function ReportSourcesPanel({
  availableClips,
  storyboard,
  busyAction,
  onAddClip,
  onAddAllClips,
  onCaptureFrame,
  onRemoveItem,
  onMoveItem,
  onUpdateCaption,
  onClearStoryboard,
}: ReportSourcesPanelProps) {
  const { t } = useI18n();
  const [captionDrafts, setCaptionDrafts] = useState<Record<string, string>>({});

  return (
    <aside className="flex h-full w-75 shrink-0 flex-col border-r border-(--rl-border-subtle) bg-(--rl-bg-surface)">
      {/* Top Section: Available Clips & Snapshots */}
      <section className="flex min-h-0 flex-1 flex-col border-b border-(--rl-border-subtle) p-3">
        <div className="mb-2 flex items-center justify-between gap-2">
          <span className="truncate text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
            {t("report_v2.available_sources")}
          </span>
          <span className="tabular-nums shrink-0 rounded bg-(--rl-bg-elevated) px-1.5 py-0.5 text-xs text-(--rl-text-muted)">
            {availableClips.length}
          </span>
        </div>

        <div className="mb-2.5 grid grid-cols-2 gap-1.5">
          <button
            type="button"
            className="rl-btn justify-center px-2 py-1.5 text-xs disabled:opacity-45"
            disabled={busyAction}
            onClick={onCaptureFrame}
            title={t("report_v2.capture_frame_tip")}
          >
            {t("report_v2.capture_frame")}
          </button>
          <button
            type="button"
            className="rl-btn justify-center px-2 py-1.5 text-xs disabled:opacity-45"
            disabled={busyAction || availableClips.length === 0}
            onClick={onAddAllClips}
            title={t("report_v2.add_all_clips_tip")}
          >
            {t("report_v2.add_all_clips")}
          </button>
        </div>

        <div className="flex min-h-0 flex-1 flex-col gap-1.5 overflow-y-auto pr-0.5">
          {availableClips.length === 0 ? (
            <div className="rounded-lg border border-dashed border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-3 text-center text-xs text-(--rl-text-muted)">
              {t("report_v2.no_clips_hint")}
            </div>
          ) : (
            availableClips.map((clip) => {
              const ts = formatMs(clip.timestampMs);
              const tooltip = `${clip.label} (${ts}) - ${clip.phase}${
                clip.notes ? `\n${clip.notes}` : ""
              }`;
              return (
                <div
                  key={clip.id}
                  title={tooltip}
                  className="flex items-center gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) px-2 py-1.5 transition-colors hover:border-(--rl-accent)"
                >
                  <div className="h-9 w-13 shrink-0 overflow-hidden rounded bg-(--rl-bg-canvas)">
                    {clip.thumbnailUrl ? (
                      <img
                        src={clip.thumbnailUrl}
                        alt={clip.label}
                        className="h-full w-full object-cover"
                      />
                    ) : (
                      <div className="flex h-full w-full items-center justify-center text-xs text-(--rl-text-muted)">
                        {ts}
                      </div>
                    )}
                  </div>

                  <div className="min-w-0 flex-1">
                    <div className="truncate text-xs font-medium text-(--rl-text-primary)">
                      {clip.label}
                    </div>
                    <div className="flex items-center gap-1.5 text-xs text-(--rl-text-muted)">
                      <span className="tabular-nums shrink-0">{ts}</span>
                      <span className="truncate">{clip.phase}</span>
                    </div>
                  </div>

                  <button
                    type="button"
                    className="rl-btn shrink-0 px-2 py-1 text-xs"
                    disabled={busyAction}
                    onClick={() => onAddClip(clip.id)}
                  >
                    + {t("report_v2.add_btn")}
                  </button>
                </div>
              );
            })
          )}
        </div>
      </section>

      {/* Bottom Section: Storyboard Queue */}
      <section className="flex min-h-0 flex-1 flex-col p-3">
        <div className="mb-2 flex items-center justify-between gap-2">
          <div className="flex min-w-0 items-center gap-1.5">
            <span className="truncate text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
              {t("report_v2.storyboard_queue")}
            </span>
            <span className="tabular-nums shrink-0 rounded bg-(--rl-accent-soft) px-1.5 py-0.5 text-xs font-semibold text-(--rl-text-primary)">
              {storyboard.length}
            </span>
          </div>
          {storyboard.length > 0 && (
            <button
              type="button"
              className="text-xs text-(--rl-text-muted) hover:text-red-400"
              onClick={onClearStoryboard}
            >
              {t("report_v2.clear_all")}
            </button>
          )}
        </div>

        <div className="flex min-h-0 flex-1 flex-col gap-2 overflow-y-auto pr-0.5">
          {storyboard.length === 0 ? (
            <div className="rounded-lg border border-dashed border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-3 text-center text-xs text-(--rl-text-muted)">
              {t("report_v2.empty_storyboard_hint")}
            </div>
          ) : (
            storyboard.map((item, idx) => {
              const draft = captionDrafts[item.id] ?? item.caption;
              const badgeLabel =
                item.sourceType === "board2d"
                  ? "2D"
                  : item.sourceType === "frame"
                    ? "IMG"
                    : "CLIP";
              return (
                <div
                  key={item.id}
                  className="flex flex-col gap-1.5 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2"
                >
                  <div className="flex items-center gap-2">
                    <div className="h-10 w-16 shrink-0 overflow-hidden rounded bg-(--rl-bg-canvas)">
                      {item.imageUrl ? (
                        <img
                          src={item.imageUrl}
                          alt={item.title}
                          className="h-full w-full object-cover"
                        />
                      ) : (
                        <div className="flex h-full w-full items-center justify-center text-xs text-(--rl-text-muted)">
                          {badgeLabel}
                        </div>
                      )}
                    </div>

                    <div className="min-w-0 flex-1">
                      <div className="flex items-center gap-1">
                        <span className="shrink-0 rounded bg-(--rl-bg-surface) px-1 py-0.5 text-xs font-semibold text-(--rl-text-muted)">
                          {badgeLabel}
                        </span>
                        <span
                          className="truncate text-xs font-medium text-(--rl-text-primary)"
                          title={item.title}
                        >
                          {item.title}
                        </span>
                      </div>
                      <div className="truncate text-xs text-(--rl-text-muted)">
                        {item.timestampLabel} - {item.phase}
                      </div>
                    </div>

                    <div className="flex shrink-0 items-center gap-0.5">
                      <button
                        type="button"
                        aria-label="Move up"
                        disabled={idx === 0}
                        onClick={() => onMoveItem(idx, -1)}
                        className="rounded px-1 py-0.5 text-xs text-(--rl-text-secondary) hover:bg-(--rl-bg-hover) disabled:opacity-30"
                      >
                        ^
                      </button>
                      <button
                        type="button"
                        aria-label="Move down"
                        disabled={idx === storyboard.length - 1}
                        onClick={() => onMoveItem(idx, 1)}
                        className="rounded px-1 py-0.5 text-xs text-(--rl-text-secondary) hover:bg-(--rl-bg-hover) disabled:opacity-30"
                      >
                        v
                      </button>
                      <button
                        type="button"
                        aria-label="Remove item"
                        onClick={() => onRemoveItem(item.id)}
                        className="rounded px-1 py-0.5 text-xs text-red-400 hover:bg-(--rl-bg-hover)"
                      >
                        x
                      </button>
                    </div>
                  </div>

                  <input
                    type="text"
                    value={draft}
                    onChange={(e) =>
                      setCaptionDrafts((prev) => ({
                        ...prev,
                        [item.id]: e.target.value,
                      }))
                    }
                    onBlur={() => {
                      if (draft !== item.caption) {
                        onUpdateCaption(item.id, draft);
                      }
                    }}
                    onKeyDown={(e) => {
                      if (e.key === "Enter") e.currentTarget.blur();
                    }}
                    placeholder={t("report_v2.caption_placeholder")}
                    className="w-full rounded border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                  />
                </div>
              );
            })
          )}
        </div>
      </section>
    </aside>
  );
}
