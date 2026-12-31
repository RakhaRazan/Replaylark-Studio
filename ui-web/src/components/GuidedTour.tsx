import { useEffect, useState } from "react";
import type { GuidedTourState, ViewportCompositionMode } from "../bridge/rpc";
import { useI18n } from "../i18n/useI18n";

const TOUR_STEPS = [
  { labelKey: "guided_tour.step1", target: '[data-tour="demo-cta"]' },
  { labelKey: "guided_tour.step2", target: '[data-tour="workspace-switcher"]' },
  { labelKey: "guided_tour.step3", target: '[data-tour="viewport-stage"]' },
  { labelKey: "guided_tour.step4", target: '[data-tour="command-palette"]' },
  { labelKey: "guided_tour.step5", target: '[data-tour="settings-btn"]' },
];

interface GuidedTourProps {
  tour: GuidedTourState;
  viewportMode: ViewportCompositionMode;
  spotlightSelector: string | null;
  onUpdateTour: (next: GuidedTourState) => void;
  onSpotlight: (selector: string | null) => void;
}

export function GuidedTour({
  tour,
  viewportMode,
  spotlightSelector,
  onUpdateTour,
  onSpotlight,
}: GuidedTourProps) {
  const { t } = useI18n();
  const [spotRect, setSpotRect] = useState<DOMRect | null>(null);
  const isChildHwnd = viewportMode === "child_hwnd_fallback";

  useEffect(() => {
    if (!spotlightSelector) {
      setSpotRect(null);
      return;
    }
    const el = document.querySelector(spotlightSelector);
    if (!el) {
      setSpotRect(null);
      return;
    }
    setSpotRect(el.getBoundingClientRect());
    const timer = window.setTimeout(() => onSpotlight(null), 2600);
    return () => window.clearTimeout(timer);
  }, [spotlightSelector, onSpotlight]);

  if (!tour.visible || tour.dismissed) return null;

  const doneCount = tour.steps_done.filter(Boolean).length;

  return (
    <>
      {spotRect && (
        <div
          className="rl-tour-spotlight"
          style={{
            left: `${spotRect.left - 4}px`,
            top: `${spotRect.top - 4}px`,
            width: `${spotRect.width + 8}px`,
            height: `${spotRect.height + 8}px`,
          }}
        />
      )}

      <aside
        className={`rl-glass fixed z-40 rounded-2xl p-3 text-xs ${
          isChildHwnd ? "right-2 bottom-2 w-64" : "right-4 bottom-16 w-72"
        }`}
      >
        <div className="flex items-center justify-between">
          <div className="flex items-center gap-2">
            <span className="font-semibold">{t("guided_tour.title")}</span>
            <span
              className="tabular-nums rounded px-1.5 py-0.5 text-[10px] font-semibold text-(--rl-accent-text)"
              style={{
                backgroundColor: "var(--rl-accent-soft)",
              }}
            >
              {doneCount}/5
            </span>
          </div>
          <div className="flex items-center gap-1">
            <button
              type="button"
              className="cursor-pointer rounded px-1.5 py-0.5 text-[11px] hover:bg-(--rl-bg-hover)"
              onClick={() =>
                onUpdateTour({ ...tour, collapsed: !tour.collapsed })
              }
              title={
                tour.collapsed
                  ? t("guided_tour.expand")
                  : t("guided_tour.collapse")
              }
              aria-label={
                tour.collapsed
                  ? t("guided_tour.expand")
                  : t("guided_tour.collapse")
              }
            >
              {tour.collapsed ? "+" : "-"}
            </button>
            <button
              type="button"
              className="cursor-pointer rounded px-1.5 py-0.5 text-[11px] hover:bg-(--rl-bg-hover)"
              onClick={() => onUpdateTour({ ...tour, dismissed: true })}
              title={t("guided_tour.dismiss")}
              aria-label={t("guided_tour.dismiss")}
            >
              x
            </button>
          </div>
        </div>

        {!tour.collapsed && (
          <ul className="mt-2.5 space-y-1.5">
            {TOUR_STEPS.map((step, idx) => {
              const done = Boolean(tour.steps_done[idx]);
              return (
                <li
                  key={step.labelKey}
                  className="flex items-center justify-between gap-2 rounded-lg px-2 py-1"
                  style={{ backgroundColor: "var(--rl-bg-elevated)" }}
                >
                  <label className="flex cursor-pointer items-center gap-2">
                    <input
                      type="checkbox"
                      checked={done}
                      onChange={() => {
                        const next = [...tour.steps_done];
                        next[idx] = !done;
                        onUpdateTour({ ...tour, steps_done: next });
                      }}
                    />
                    <span
                      className={done ? "line-through opacity-60" : ""}
                    >
                      {t(step.labelKey)}
                    </span>
                  </label>
                  <button
                    type="button"
                    onClick={() => onSpotlight(step.target)}
                    className="cursor-pointer text-[10px] font-semibold text-(--rl-accent-text)"
                  >
                    {t("guided_tour.show_me")}
                  </button>
                </li>
              );
            })}
          </ul>
        )}
      </aside>
    </>
  );
}
