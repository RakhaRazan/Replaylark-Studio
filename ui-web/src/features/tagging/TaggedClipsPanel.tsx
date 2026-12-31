import { useMemo, useState } from "react";
import type {
  AutoSuggestScanState,
  ClipSentiment,
  SuggestedMomentItem,
  TaggedClipItem,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import { formatTimecodeFrames } from "../../utils/timecode";

export interface TaggedClipsPanelProps {
  clips: TaggedClipItem[];
  suggestions: SuggestedMomentItem[];
  scan: AutoSuggestScanState;
  mediaDurationMs: number;
  playheadMsRef: React.MutableRefObject<number>;
  onStartAutoSuggest: () => void;
  onCancelAutoSuggest: () => void;
  onAcceptSuggestion: (id: string) => void;
  onSkipSuggestion: (id: string) => void;
  onAcceptHighConfidence: () => void;
  onPreviewRange: (inMs: number, outMs: number, loop: boolean) => void;
  onUpdateClip: (patch: {
    clipId: string;
    inMs?: number;
    outMs?: number;
    label?: string;
    sentiment?: ClipSentiment;
    notes?: string;
  }) => void;
  onDeleteClip: (clipId: string) => void;
  onSendToEditor: (clipIds: string[]) => void;
}

export function TaggedClipsPanel({
  clips,
  suggestions,
  scan,
  mediaDurationMs,
  playheadMsRef,
  onStartAutoSuggest,
  onCancelAutoSuggest,
  onAcceptSuggestion,
  onSkipSuggestion,
  onAcceptHighConfidence,
  onPreviewRange,
  onUpdateClip,
  onDeleteClip,
  onSendToEditor,
}: TaggedClipsPanelProps) {
  const { t } = useI18n();
  const [activeTab, setActiveTab] = useState<"clips" | "suggested">("clips");
  const [searchQuery, setSearchQuery] = useState("");
  const [viewMode, setViewMode] = useState<"time" | "group">("time");
  const [sentimentFilter, setSentimentFilter] = useState<"all" | ClipSentiment>("all");
  const [selectedIds, setSelectedIds] = useState<Set<string>>(() => new Set());
  const [focusedClipId, setFocusedClipId] = useState<string | null>(null);
  const [notesDraft, setNotesDraft] = useState("");

  const pendingSuggestions = useMemo(
    () => suggestions.filter((s) => s.status === "pending"),
    [suggestions]
  );

  const highConfCount = useMemo(
    () => pendingSuggestions.filter((s) => s.confidence >= 0.75).length,
    [pendingSuggestions]
  );

  const filteredClips = useMemo(() => {
    const q = searchQuery.trim().toLowerCase();
    const list = clips.filter((c) => {
      if (sentimentFilter !== "all" && c.sentiment !== sentimentFilter) return false;
      if (!q) return true;
      return (
        c.label.toLowerCase().includes(q) ||
        c.groupName.toLowerCase().includes(q) ||
        c.notes.toLowerCase().includes(q)
      );
    });
    if (viewMode === "group") {
      return [...list].sort((a, b) =>
        a.groupName === b.groupName ? a.inMs - b.inMs : a.groupName.localeCompare(b.groupName)
      );
    }
    return [...list].sort((a, b) => a.inMs - b.inMs);
  }, [clips, searchQuery, sentimentFilter, viewMode]);

  const focusedClip = useMemo(
    () => clips.find((c) => c.id === focusedClipId) ?? null,
    [clips, focusedClipId]
  );

  const toggleSelect = (id: string) => {
    setSelectedIds((prev) => {
      const next = new Set(prev);
      if (next.has(id)) next.delete(id);
      else next.add(id);
      return next;
    });
  };

  const handleFocusClip = (clip: TaggedClipItem) => {
    setFocusedClipId(clip.id);
    setNotesDraft(clip.notes);
    onPreviewRange(clip.inMs, clip.outMs, false);
  };

  const selectedArray = useMemo(
    () => clips.filter((c) => selectedIds.has(c.id)).map((c) => c.id),
    [clips, selectedIds]
  );

  return (
    <aside className="rl-surface flex w-[320px] shrink-0 flex-col border-l">
      {/* Top Auto-Suggest Moments CTA + Live Progress */}
      <div
        className="flex flex-col gap-2 border-b p-3"
        style={{ borderColor: "var(--rl-border-subtle)" }}
      >
        {!scan.running ? (
          <button
            type="button"
            className="rl-btn rl-btn-primary w-full justify-center py-2 text-xs"
            onClick={() => {
              setActiveTab("suggested");
              onStartAutoSuggest();
            }}
            title={t("auto_suggest.button_tip")}
          >
            <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="m12 3-1.9 5.8a2 2 0 0 1-1.3 1.3L3 12l5.8 1.9a2 2 0 0 1 1.3 1.3L12 21l1.9-5.8a2 2 0 0 1 1.3-1.3L21 12l-5.8-1.9a2 2 0 0 1-1.3-1.3L12 3Z" />
            </svg>
            {t("auto_suggest.button")}
          </button>
        ) : (
          <div
            className="flex flex-col gap-1.5 rounded-lg border p-2"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              borderColor: "var(--rl-accent)",
            }}
          >
            <div className="flex items-center justify-between text-[11px]">
              <span className="font-semibold">
                {t(scan.stageKey || "auto_suggest.scanning")}
              </span>
              <span className="font-mono tabular-nums">
                {Math.round(scan.progress * 100)}%
              </span>
            </div>
            <div
              className="h-1.5 w-full overflow-hidden rounded-full"
              style={{ backgroundColor: "var(--rl-border-strong)" }}
            >
              <div
                className="h-full transition-all duration-150"
                style={{
                  width: `${Math.round(scan.progress * 100)}%`,
                  backgroundColor: "var(--rl-accent)",
                }}
              />
            </div>
            <button
              type="button"
              className="rl-btn w-full py-0.5 text-[11px]"
              onClick={onCancelAutoSuggest}
            >
              {t("common.cancel")}
            </button>
          </div>
        )}

        {/* 2-Tab Switch: Clips (M) | Suggested (N) */}
        <div
          className="grid grid-cols-2 gap-1 rounded-lg p-1"
          style={{ backgroundColor: "var(--rl-bg-elevated)" }}
        >
          <button
            type="button"
            className={`flex items-center justify-center gap-1.5 rounded-md px-2 py-1 text-xs font-semibold ${
              activeTab === "clips" ? "text-white" : ""
            }`}
            style={
              activeTab === "clips"
                ? { backgroundColor: "var(--rl-accent)" }
                : { color: "var(--rl-text-secondary)" }
            }
            onClick={() => setActiveTab("clips")}
          >
            <span>{t("auto_suggest.tab_clips")}</span>
            <span
              className="rounded-full px-1.5 text-[10px] tabular-nums"
              style={{
                backgroundColor:
                  activeTab === "clips"
                    ? "rgba(0, 0, 0, 0.22)"
                    : "var(--rl-bg-surface)",
              }}
            >
              {clips.length}
            </span>
          </button>
          <button
            type="button"
            className={`flex items-center justify-center gap-1.5 rounded-md px-2 py-1 text-xs font-semibold ${
              activeTab === "suggested" ? "text-white" : ""
            }`}
            style={
              activeTab === "suggested"
                ? { backgroundColor: "var(--rl-accent)" }
                : { color: "var(--rl-text-secondary)" }
            }
            onClick={() => setActiveTab("suggested")}
          >
            <span>{t("auto_suggest.tab_suggested")}</span>
            <span
              className={`rounded-full px-1.5 text-[10px] tabular-nums ${
                pendingSuggestions.length > 0 && activeTab !== "suggested"
                  ? "text-(--rl-accent-text)"
                  : ""
              }`}
              style={
                pendingSuggestions.length > 0 && activeTab !== "suggested"
                  ? {
                      backgroundColor: "var(--rl-accent-soft)",
                    }
                  : {
                      backgroundColor:
                        activeTab === "suggested"
                          ? "rgba(0, 0, 0, 0.22)"
                          : "var(--rl-bg-surface)",
                    }
              }
            >
              {pendingSuggestions.length}
            </span>
          </button>
        </div>
      </div>

      {/* TAB 1: CLIPS */}
      {activeTab === "clips" ? (
        <>
          {/* Search + View Toggle + Sentiment Filter Pills */}
          <div
            className="flex flex-col gap-2 border-b p-2.5"
            style={{ borderColor: "var(--rl-border-subtle)" }}
          >
            <div className="relative">
              <svg
                className="pointer-events-none absolute top-1/2 left-2.5 h-3.5 w-3.5 -translate-y-1/2"
                style={{ color: "var(--rl-text-muted)" }}
                viewBox="0 0 24 24"
                fill="none"
                stroke="currentColor"
                strokeWidth="2"
              >
                <circle cx="11" cy="11" r="8" />
                <path d="m21 21-4.3-4.3" />
              </svg>
              <input
                type="text"
                value={searchQuery}
                onChange={(e) => setSearchQuery(e.target.value)}
                placeholder={t("tagging.search_placeholder")}
                className="w-full rounded-md border py-1 pr-2 pl-8 text-xs outline-none focus:border-(--rl-accent)"
                style={{
                  backgroundColor: "var(--rl-bg-elevated)",
                  borderColor: "var(--rl-border-subtle)",
                }}
              />
            </div>

            <div className="flex items-center justify-between gap-1 text-[11px]">
              <div className="flex gap-1">
                <button
                  type="button"
                  className={`rounded px-2 py-0.5 font-semibold ${
                    viewMode === "time" ? "text-white" : ""
                  }`}
                  style={
                    viewMode === "time"
                      ? { backgroundColor: "var(--rl-accent)" }
                      : {
                          backgroundColor: "var(--rl-bg-elevated)",
                          color: "var(--rl-text-secondary)",
                        }
                  }
                  onClick={() => setViewMode("time")}
                >
                  {t("tagging.view_by_time")}
                </button>
                <button
                  type="button"
                  className={`rounded px-2 py-0.5 font-semibold ${
                    viewMode === "group" ? "text-white" : ""
                  }`}
                  style={
                    viewMode === "group"
                      ? { backgroundColor: "var(--rl-accent)" }
                      : {
                          backgroundColor: "var(--rl-bg-elevated)",
                          color: "var(--rl-text-secondary)",
                        }
                  }
                  onClick={() => setViewMode("group")}
                >
                  {t("tagging.view_by_group")}
                </button>
              </div>
              <div className="flex gap-1">
                <button
                  type="button"
                  className="text-[11px] text-(--rl-accent-text) hover:underline"
                  onClick={() => setSelectedIds(new Set(filteredClips.map((c) => c.id)))}
                >
                  {t("tagging.select_all")}
                </button>
                <span style={{ color: "var(--rl-text-muted)" }}>|</span>
                <button
                  type="button"
                  className="text-[11px] hover:underline"
                  style={{ color: "var(--rl-text-secondary)" }}
                  onClick={() => setSelectedIds(new Set())}
                >
                  {t("tagging.clear_selection")}
                </button>
              </div>
            </div>

            <div className="grid grid-cols-4 gap-1 text-[10px]">
              {(["all", "positive", "negative", "neutral"] as const).map((s) => (
                <button
                  key={s}
                  type="button"
                  className={`rounded py-0.5 font-semibold ${
                    sentimentFilter === s ? "text-white" : ""
                  }`}
                  style={
                    sentimentFilter === s
                      ? { backgroundColor: "var(--rl-accent)" }
                      : {
                          backgroundColor: "var(--rl-bg-elevated)",
                          color: "var(--rl-text-secondary)",
                        }
                  }
                  onClick={() => setSentimentFilter(s)}
                >
                  {t(`tagging.filter_${s}`)}
                </button>
              ))}
            </div>
          </div>

          {/* Clips List */}
          <div className="flex-1 space-y-1.5 overflow-y-auto p-2.5">
            {filteredClips.length === 0 ? (
              <div
                className="flex h-32 flex-col items-center justify-center rounded-lg border border-dashed p-4 text-center text-xs"
                style={{
                  borderColor: "var(--rl-border-subtle)",
                  color: "var(--rl-text-muted)",
                }}
              >
                <svg className="mb-1.5 h-5 w-5 opacity-60" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
                  <rect x="2" y="2" width="20" height="20" rx="2.18" ry="2.18" />
                  <line x1="7" y1="2" x2="7" y2="22" />
                  <line x1="17" y1="2" x2="17" y2="22" />
                </svg>
                {clips.length === 0
                  ? t("tagging.no_clips_empty")
                  : t("tagging.no_clips_filtered")}
              </div>
            ) : (
              filteredClips.map((clip) => {
                const isSelected = selectedIds.has(clip.id);
                const isFocused = focusedClipId === clip.id;
                const sentimentColor =
                  clip.sentiment === "positive"
                    ? "var(--rl-status-ok)"
                    : clip.sentiment === "negative"
                    ? "var(--rl-status-err)"
                    : "var(--rl-text-muted)";

                return (
                  <div
                    key={clip.id}
                    onClick={() => handleFocusClip(clip)}
                    className="flex cursor-pointer gap-2 rounded-lg border p-2 transition-colors"
                    style={{
                      backgroundColor: isFocused
                        ? "var(--rl-accent-soft)"
                        : "var(--rl-bg-elevated)",
                      borderColor: isFocused
                        ? "var(--rl-accent)"
                        : "var(--rl-border-subtle)",
                    }}
                  >
                    <input
                      type="checkbox"
                      checked={isSelected}
                      onChange={(e) => {
                        e.stopPropagation();
                        toggleSelect(clip.id);
                      }}
                      onClick={(e) => e.stopPropagation()}
                      className="mt-1 h-3.5 w-3.5 shrink-0 accent-(--rl-accent)"
                    />

                    {/* Thumbnail */}
                    <div
                      className="relative h-11 w-16 shrink-0 overflow-hidden rounded border"
                      style={{
                        backgroundColor: "var(--rl-bg-canvas)",
                        borderColor: "var(--rl-border-subtle)",
                      }}
                    >
                      {clip.thumbnailUrl ? (
                        <img
                          src={clip.thumbnailUrl}
                          alt={clip.label}
                          className="h-full w-full object-cover"
                        />
                      ) : (
                        <div className="flex h-full w-full items-center justify-center opacity-40">
                          <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
                            <rect x="2" y="2" width="20" height="20" rx="2" />
                          </svg>
                        </div>
                      )}
                    </div>

                    {/* Metadata */}
                    <div className="min-w-0 flex-1">
                      <div className="flex items-center justify-between gap-1">
                        <span className="truncate text-xs font-semibold">
                          {clip.label}
                        </span>
                        <span
                          className="h-2 w-2 shrink-0 rounded-full"
                          style={{ backgroundColor: sentimentColor }}
                        />
                      </div>
                      <div
                        className="mt-0.5 flex items-center justify-between font-mono text-[10px] tabular-nums"
                        style={{ color: "var(--rl-text-secondary)" }}
                      >
                        <span>{formatTimecodeFrames(clip.inMs)}</span>
                        <span>{(clip.durationMs / 1000).toFixed(1)}s</span>
                      </div>
                      {clip.notes && (
                        <p
                          className="mt-0.5 truncate text-[10px]"
                          style={{ color: "var(--rl-text-muted)" }}
                        >
                          {clip.notes}
                        </p>
                      )}
                    </div>
                  </div>
                );
              })
            )}
          </div>

          {/* Inline Quick Trimmer for Focused Clip */}
          {focusedClip && (
            <div
              className="flex flex-col gap-2 border-t p-2.5 text-xs"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-strong)",
              }}
            >
              <div className="flex items-center justify-between">
                <span className="truncate text-[11px] font-bold">
                  {t("tagging.trimmer_title")}: {focusedClip.label}
                </span>
                <button
                  type="button"
                  className="rl-btn rl-btn-ghost p-1 text-red-400"
                  title="Delete Clip"
                  onClick={() => {
                    onDeleteClip(focusedClip.id);
                    setFocusedClipId(null);
                  }}
                >
                  <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
                    <path d="M3 6h18" />
                    <path d="M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6" />
                    <path d="M8 6V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2" />
                  </svg>
                </button>
              </div>

              <div className="grid grid-cols-4 gap-1 text-[10px]">
                <button
                  type="button"
                  className="rl-btn px-1 py-1 text-[10px]"
                  onClick={() => {
                    const cur = playheadMsRef.current;
                    if (cur < focusedClip.outMs - 250) {
                      onUpdateClip({ clipId: focusedClip.id, inMs: cur });
                    }
                  }}
                >
                  {t("tagging.set_in")}
                </button>
                <button
                  type="button"
                  className="rl-btn px-1 py-1 text-[10px]"
                  onClick={() => {
                    const cur = playheadMsRef.current;
                    if (cur > focusedClip.inMs + 250) {
                      onUpdateClip({ clipId: focusedClip.id, outMs: cur });
                    }
                  }}
                >
                  {t("tagging.set_out")}
                </button>
                <button
                  type="button"
                  className="rl-btn px-1 py-1 text-[10px]"
                  onClick={() =>
                    onUpdateClip({
                      clipId: focusedClip.id,
                      inMs: Math.max(0, focusedClip.inMs - 1000),
                    })
                  }
                >
                  In -1s
                </button>
                <button
                  type="button"
                  className="rl-btn px-1 py-1 text-[10px]"
                  onClick={() =>
                    onUpdateClip({
                      clipId: focusedClip.id,
                      outMs: Math.min(
                        mediaDurationMs || focusedClip.outMs + 1000,
                        focusedClip.outMs + 1000
                      ),
                    })
                  }
                >
                  Out +1s
                </button>
              </div>

              <div className="flex items-center gap-1">
                <button
                  type="button"
                  className="rl-btn flex-1 py-1 text-[11px]"
                  onClick={() =>
                    onPreviewRange(focusedClip.inMs, focusedClip.outMs, false)
                  }
                >
                  {t("tagging.play_clip")}
                </button>
                <button
                  type="button"
                  className="rl-btn flex-1 py-1 text-[11px]"
                  onClick={() =>
                    onPreviewRange(focusedClip.inMs, focusedClip.outMs, true)
                  }
                >
                  {t("tagging.loop_clip")}
                </button>
              </div>

              <div className="flex gap-1">
                <input
                  type="text"
                  value={notesDraft}
                  onChange={(e) => setNotesDraft(e.target.value)}
                  placeholder={t("tagging.notes_label")}
                  className="min-w-0 flex-1 rounded border px-2 py-1 text-[11px] outline-none focus:border-(--rl-accent)"
                  style={{
                    backgroundColor: "var(--rl-bg-surface)",
                    borderColor: "var(--rl-border-subtle)",
                  }}
                />
                <button
                  type="button"
                  className="rl-btn rl-btn-primary px-2 py-1 text-[11px]"
                  onClick={() =>
                    onUpdateClip({ clipId: focusedClip.id, notes: notesDraft })
                  }
                >
                  {t("common.save")}
                </button>
              </div>
            </div>
          )}

          {/* Prominent Bottom CTA: Send Selected to Editor */}
          <div
            className="border-t p-2.5"
            style={{ borderColor: "var(--rl-border-subtle)" }}
          >
            <button
              type="button"
              disabled={clips.length === 0}
              className="rl-btn rl-btn-primary w-full justify-center py-2 text-xs disabled:opacity-45"
              onClick={() =>
                onSendToEditor(
                  selectedArray.length > 0 ? selectedArray : clips.map((c) => c.id)
                )
              }
            >
              {t("tagging.send_to_editor")} (
              {selectedArray.length > 0 ? selectedArray.length : clips.length})
            </button>
          </div>
        </>
      ) : (
        /* TAB 2: SUGGESTED MOMENTS */
        <div className="flex min-h-0 flex-1 flex-col">
          {highConfCount > 0 && (
            <div
              className="border-b p-2.5"
              style={{ borderColor: "var(--rl-border-subtle)" }}
            >
              <button
                type="button"
                className="rl-btn rl-btn-primary w-full justify-center py-1.5 text-[11px]"
                onClick={onAcceptHighConfidence}
              >
                {t("auto_suggest.accept_all_high")} ({highConfCount})
              </button>
            </div>
          )}

          <div className="flex-1 space-y-2 overflow-y-auto p-2.5">
            {pendingSuggestions.length === 0 ? (
              <div
                className="flex h-36 flex-col items-center justify-center rounded-lg border border-dashed p-4 text-center text-xs"
                style={{
                  borderColor: "var(--rl-border-subtle)",
                  color: "var(--rl-text-muted)",
                }}
              >
                <svg className="mb-1.5 h-5 w-5 opacity-60" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
                  <path d="m12 3-1.9 5.8a2 2 0 0 1-1.3 1.3L3 12l5.8 1.9a2 2 0 0 1 1.3 1.3L12 21l1.9-5.8a2 2 0 0 1 1.3-1.3L21 12l-5.8-1.9a2 2 0 0 1-1.3-1.3L12 3Z" />
                </svg>
                {t("auto_suggest.empty_state")}
              </div>
            ) : (
              pendingSuggestions.map((s) => {
                const confPct = Math.round(s.confidence * 100);
                const reasonText =
                  s.reasonCode === "crowd_wide_shot"
                    ? `${t("auto_suggest.reason_crowd")} +${s.crowdPeakDb.toFixed(1)} dB`
                    : `${s.activePlayers} ${t("auto_suggest.reason_players_wide")}`;

                return (
                  <div
                    key={s.id}
                    className="flex flex-col gap-1.5 rounded-lg border p-2.5"
                    style={{
                      backgroundColor: "var(--rl-bg-elevated)",
                      borderColor: "var(--rl-border-subtle)",
                    }}
                  >
                    <div className="flex items-center justify-between gap-2">
                      <span className="truncate text-xs font-semibold">
                        {s.suggestedLabel}
                      </span>
                      <span className="font-mono text-[10px] font-semibold tabular-nums">
                        {formatTimecodeFrames(s.startMs)}
                      </span>
                    </div>

                    <div
                      className="text-[11px]"
                      style={{ color: "var(--rl-text-secondary)" }}
                    >
                      {reasonText}
                    </div>

                    {/* Confidence bar */}
                    <div className="flex items-center gap-2">
                      <div
                        className="h-1.5 flex-1 overflow-hidden rounded-full"
                        style={{ backgroundColor: "var(--rl-border-strong)" }}
                      >
                        <div
                          className="h-full rounded-full"
                          style={{
                            width: `${confPct}%`,
                            backgroundColor:
                              confPct >= 75
                                ? "var(--rl-status-ok)"
                                : "var(--rl-status-warn)",
                          }}
                        />
                      </div>
                      <span className="font-mono text-[10px] font-semibold tabular-nums">
                        {confPct}%
                      </span>
                    </div>

                    <div className="mt-1 flex items-center gap-1">
                      <button
                        type="button"
                        className="rl-btn flex-1 py-1 text-[11px]"
                        onClick={() => onPreviewRange(s.startMs, s.endMs, false)}
                      >
                        {t("auto_suggest.preview")}
                      </button>
                      <button
                        type="button"
                        className="rl-btn rl-btn-primary px-2 py-1 text-[11px]"
                        onClick={() => onAcceptSuggestion(s.id)}
                      >
                        {t("auto_suggest.accept")}
                      </button>
                      <button
                        type="button"
                        className="rl-btn rl-btn-ghost px-2 py-1 text-[11px]"
                        onClick={() => onSkipSuggestion(s.id)}
                        title={t("auto_suggest.skip")}
                      >
                        {t("auto_suggest.skip")}
                      </button>
                    </div>
                  </div>
                );
              })
            )}
          </div>
        </div>
      )}
    </aside>
  );
}
