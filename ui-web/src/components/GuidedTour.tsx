import { useEffect, useState } from "react";
import type { GuidedTourState } from "../bridge/rpc";

const TOUR_STEPS = [
  { label: "Open Match or 3D Demo", target: '[data-tour="demo-cta"]' },
  { label: "Tag First Event Clip", target: '[data-tour="workspace-switcher"]' },
  { label: "Add 3D Pitch Graphic", target: '[data-tour="viewport-stage"]' },
  { label: "Insert Stop-Frame", target: '[data-tour="command-palette"]' },
  { label: "Export Breakdown / PDF", target: '[data-tour="settings-btn"]' },
];

interface GuidedTourProps {
  tour: GuidedTourState;
  spotlightSelector: string | null;
  onUpdateTour: (next: GuidedTourState) => void;
  onSpotlight: (selector: string | null) => void;
}

export function GuidedTour({
  tour,
  spotlightSelector,
  onUpdateTour,
  onSpotlight,
}: GuidedTourProps) {
  const [spotRect, setSpotRect] = useState<DOMRect | null>(null);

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

      <aside className="rl-glass fixed bottom-16 right-4 z-40 w-72 rounded-2xl p-3 text-xs">
        <div className="flex items-center justify-between">
          <div className="flex items-center gap-2">
            <span className="font-semibold">Quick Tour</span>
            <span
              className="tabular-nums rounded px-1.5 py-0.5 text-[10px] font-semibold"
              style={{
                backgroundColor: "var(--rl-accent-soft)",
                color: "var(--rl-accent-highlight)",
              }}
            >
              {doneCount}/5
            </span>
          </div>
          <div className="flex items-center gap-1">
            <button
              type="button"
              className="cursor-pointer rounded px-1.5 py-0.5 text-[11px] hover:bg-[var(--rl-bg-hover)]"
              onClick={() =>
                onUpdateTour({ ...tour, collapsed: !tour.collapsed })
              }
            >
              {tour.collapsed ? "+" : "-"}
            </button>
            <button
              type="button"
              className="cursor-pointer rounded px-1.5 py-0.5 text-[11px] hover:bg-[var(--rl-bg-hover)]"
              onClick={() => onUpdateTour({ ...tour, dismissed: true })}
              title="Dismiss Guided Tour"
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
                  key={step.label}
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
                      {step.label}
                    </span>
                  </label>
                  <button
                    type="button"
                    onClick={() => onSpotlight(step.target)}
                    className="cursor-pointer text-[10px] font-semibold"
                    style={{ color: "var(--rl-accent-highlight)" }}
                  >
                    Show me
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
