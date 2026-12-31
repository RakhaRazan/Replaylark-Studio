import { memo, useMemo, useState } from "react";
import {
  rpcBridge,
  type BroadcastTransitionType,
  type TimelineSequencePayload,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";

type FxCategory =
  | "all"
  | "color"
  | "sharpen_blur"
  | "transform"
  | "stabilize"
  | "transitions"
  | "audio";

interface FxCatalogItem {
  id: string;
  kind: "effect" | "transition" | "stabilize";
  category: Exclude<FxCategory, "all">;
  titleKey: string;
  descKey: string;
  transitionType?: BroadcastTransitionType;
}

const FX_CATALOG: FxCatalogItem[] = [
  {
    id: "color_grade_uber",
    kind: "effect",
    category: "color",
    titleKey: "effects_e3.fx_color_grade",
    descKey: "fx_browser_e4.desc_color_grade",
  },
  {
    id: "cas_sharpen",
    kind: "effect",
    category: "sharpen_blur",
    titleKey: "effects_e3.fx_cas_sharpen",
    descKey: "fx_browser_e4.desc_cas_sharpen",
  },
  {
    id: "gaussian_blur",
    kind: "effect",
    category: "sharpen_blur",
    titleKey: "effects_e3.fx_gaussian_blur",
    descKey: "fx_browser_e4.desc_gaussian_blur",
  },
  {
    id: "transform_2d",
    kind: "effect",
    category: "transform",
    titleKey: "effects_e3.fx_transform_2d",
    descKey: "fx_browser_e4.desc_transform_2d",
  },
  {
    id: "sideline_stabilize",
    kind: "stabilize",
    category: "stabilize",
    titleKey: "stabilize_e5.title",
    descKey: "stabilize_e5.desc_card",
  },
  {
    id: "audio_gain_tone",
    kind: "effect",
    category: "audio",
    titleKey: "effects_e3.fx_audio_gain_tone",
    descKey: "fx_browser_e4.desc_audio_gain_tone",
  },
  {
    id: "trans_dissolve",
    kind: "transition",
    category: "transitions",
    titleKey: "transitions_e4.dissolve",
    descKey: "transitions_e4.desc_dissolve",
    transitionType: "dissolve",
  },
  {
    id: "trans_dip_to_black",
    kind: "transition",
    category: "transitions",
    titleKey: "transitions_e4.dip_to_black",
    descKey: "transitions_e4.desc_dip_to_black",
    transitionType: "dip_to_black",
  },
  {
    id: "trans_wipe",
    kind: "transition",
    category: "transitions",
    titleKey: "transitions_e4.wipe",
    descKey: "transitions_e4.desc_wipe",
    transitionType: "wipe",
  },
  {
    id: "trans_slide",
    kind: "transition",
    category: "transitions",
    titleKey: "transitions_e4.slide",
    descKey: "transitions_e4.desc_slide",
    transitionType: "slide",
  },
  {
    id: "trans_push",
    kind: "transition",
    category: "transitions",
    titleKey: "transitions_e4.push",
    descKey: "transitions_e4.desc_push",
    transitionType: "push",
  },
];

export interface FxBrowserPanelProps {
  selectedStripId: string | null;
  selectedOverlapId: string | null;
  onSequenceChange: (seq: TimelineSequencePayload) => void;
  onPushToast: (message: string, kind?: ToastKind) => void;
  onActivateGizmoForStrip?: (stripId: string) => void;
}

export const FxBrowserPanel = memo(function FxBrowserPanel({
  selectedStripId,
  selectedOverlapId,
  onSequenceChange,
  onPushToast,
  onActivateGizmoForStrip,
}: FxBrowserPanelProps) {
  const { t } = useI18n();
  const [query, setQuery] = useState("");
  const [category, setCategory] = useState<FxCategory>("all");

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return FX_CATALOG.filter((item) => {
      if (category !== "all" && item.category !== category) return false;
      if (!q) return true;
      return (
        t(item.titleKey).toLowerCase().includes(q) ||
        t(item.descKey).toLowerCase().includes(q) ||
        item.id.includes(q)
      );
    });
  }, [category, query, t]);

  const applyItem = async (item: FxCatalogItem) => {
    if (item.kind === "stabilize") {
      if (!selectedStripId) {
        onPushToast(t("fx_browser_e4.select_clip_first"), "info");
        return;
      }
      try {
        await rpcBridge.invoke("stabilize.analyze", { stripId: selectedStripId });
        onPushToast(t("stabilize_e5.queued_toast"), "success");
      } catch (err) {
        onPushToast(
          err instanceof Error ? err.message : "Failed to start stabilization",
          "error"
        );
      }
      return;
    }
    if (item.kind === "effect") {
      if (!selectedStripId) {
        onPushToast(t("fx_browser_e4.select_clip_first"), "info");
        return;
      }
      try {
        const res = await rpcBridge.invoke<{ sequence?: TimelineSequencePayload }>(
          "effects.addToStrip",
          { stripId: selectedStripId, effectId: item.id }
        );
        if (res.sequence) onSequenceChange(res.sequence);
        if (item.id === "transform_2d") {
          onActivateGizmoForStrip?.(selectedStripId);
        }
        onPushToast(`${t(item.titleKey)} - ${t("common.apply")}`, "success");
      } catch (err) {
        onPushToast(
          err instanceof Error ? err.message : "Failed to apply effect",
          "error"
        );
      }
    } else if (item.transitionType) {
      if (!selectedOverlapId) {
        onPushToast(t("fx_browser_e4.select_overlap_first"), "info");
        return;
      }
      try {
        const res = await rpcBridge.invoke<{ sequence?: TimelineSequencePayload }>(
          "transition.setType",
          { overlapId: selectedOverlapId, type: item.transitionType }
        );
        if (res.sequence) onSequenceChange(res.sequence);
        onPushToast(`${t(item.titleKey)} - ${t("common.apply")}`, "success");
      } catch (err) {
        onPushToast(
          err instanceof Error ? err.message : "Failed to apply transition",
          "error"
        );
      }
    }
  };

  const renderIcon = (item: FxCatalogItem) => {
    if (item.category === "color") {
      return (
        <svg className="h-3.5 w-3.5 shrink-0" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
          <circle cx="12" cy="12" r="9" />
          <path d="M12 3v18M3 12h18" />
        </svg>
      );
    }
    if (item.category === "sharpen_blur") {
      return (
        <svg className="h-3.5 w-3.5 shrink-0" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
          <polygon points="12 2 22 20 2 20" />
        </svg>
      );
    }
    if (item.category === "transform") {
      return (
        <svg className="h-3.5 w-3.5 shrink-0" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
          <path d="M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5" />
        </svg>
      );
    }
    if (item.category === "audio") {
      return (
        <svg className="h-3.5 w-3.5 shrink-0" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
          <path d="M11 5L6 9H2v6h4l5 4V5z" />
          <path d="M15.5 8.5a5 5 0 0 1 0 7" />
        </svg>
      );
    }
    return (
      <svg className="h-3.5 w-3.5 shrink-0" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <rect x="3" y="5" width="10" height="14" rx="1.5" />
        <rect x="11" y="5" width="10" height="14" rx="1.5" opacity="0.6" />
      </svg>
    );
  };

  const categories: Array<{ id: FxCategory; labelKey: string }> = [
    { id: "all", labelKey: "fx_browser_e4.cat_all" },
    { id: "color", labelKey: "fx_browser_e4.cat_color" },
    { id: "sharpen_blur", labelKey: "fx_browser_e4.cat_sharpen_blur" },
    { id: "transform", labelKey: "fx_browser_e4.cat_transform" },
    { id: "stabilize", labelKey: "stabilize_e5.cat_stabilize" },
    { id: "transitions", labelKey: "fx_browser_e4.cat_transitions" },
    { id: "audio", labelKey: "fx_browser_e4.cat_audio" },
  ];

  return (
    <div className="flex min-h-0 flex-1 flex-col gap-2 p-2.5 text-xs">
      <div className="flex items-center justify-between">
        <span className="text-[11px] font-bold uppercase tracking-wider">
          {t("fx_browser_e4.title")}
        </span>
      </div>

      <input
        type="text"
        value={query}
        onChange={(e) => setQuery(e.target.value)}
        placeholder={t("fx_browser_e4.search_placeholder")}
        aria-label={t("fx_browser_e4.search_placeholder")}
        className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-elevated) px-2 py-1 text-[11px] outline-none focus:border-(--rl-accent)"
      />

      <div className="flex flex-wrap gap-1">
        {categories.map((cat) => (
          <button
            key={cat.id}
            type="button"
            onClick={() => setCategory(cat.id)}
            className={`rounded-full px-2 py-0.5 text-[10px] font-semibold transition-colors ${
              category === cat.id
                ? "bg-(--rl-accent) text-white"
                : "bg-(--rl-bg-elevated) text-(--rl-text-secondary) hover:text-(--rl-text-primary)"
            }`}
          >
            {t(cat.labelKey)}
          </button>
        ))}
      </div>

      <div className="grid min-h-0 flex-1 grid-cols-2 content-start gap-1.5 overflow-y-auto pr-0.5">
        {filtered.map((item) => (
          <div
            key={item.id}
            draggable
            onDragStart={(e) => {
              if (item.kind === "effect") {
                e.dataTransfer.setData("application/x-replaylark-fx", item.id);
              } else if (item.transitionType) {
                e.dataTransfer.setData(
                  "application/x-replaylark-transition",
                  item.transitionType
                );
              }
              e.dataTransfer.effectAllowed = "copy";
            }}
            onClick={() => void applyItem(item)}
            title={t("fx_browser_e4.drag_or_click_tip")}
            className="flex cursor-pointer flex-col justify-between gap-1 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2 transition-colors hover:border-(--rl-accent)"
          >
            <div className="flex items-center gap-1.5 text-(--rl-accent-text)">
              {renderIcon(item)}
              <span className="truncate text-[10px] font-bold text-(--rl-text-primary)">
                {t(item.titleKey)}
              </span>
            </div>
            <p className="line-clamp-2 text-[9px] leading-tight text-(--rl-text-muted)">
              {t(item.descKey)}
            </p>
            <span className="self-end rounded bg-(--rl-accent-soft) px-1.5 py-0.5 text-[9px] font-semibold text-(--rl-accent-text)">
              {t("common.apply")}
            </span>
          </div>
        ))}
      </div>
    </div>
  );
});
