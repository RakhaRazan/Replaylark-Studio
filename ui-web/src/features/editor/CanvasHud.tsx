import { useCallback, useEffect, useRef, useState } from "react";
import type {
  EditorToolId,
  GraphicObjectItem,
  NormPoint,
  ViewportCompositionMode,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

export interface CanvasHudProps {
  viewportMode: ViewportCompositionMode;
  activeTool: EditorToolId;
  objects: GraphicObjectItem[];
  selectedIds: string[];
  calibratingManual: boolean;
  manualPoints: NormPoint[];
  reanchoringObjectId: string | null;
  acquireAirspaceLock?: (id: string) => void;
  releaseAirspaceLock?: (id: string) => void;
  onSelectIds: (ids: string[]) => void;
  onCreateObject: (
    type: Exclude<EditorToolId, "select">,
    coords: Record<string, unknown>
  ) => Promise<void>;
  onMoveHandle: (
    id: string,
    handleIndex: number,
    x: number,
    y: number,
    commit: boolean
  ) => void;
  onPromoteArrowMidpoint: (
    id: string,
    x: number,
    y: number
  ) => Promise<number>;
  onDragSelectedDelta: (dx: number, dy: number, coalesceKey: string) => void;
  onUpdateText: (id: string, text: string) => void;
  onPlaceManualPoint: (index: number, x: number, y: number) => void;
  onReanchorAt: (objectId: string, x: number, y: number) => void;
  onReturnToSelect: () => void;
}

interface InlineTextState {
  mode: "create" | "edit";
  objectId?: string;
  x: number;
  y: number;
  value: string;
}

export function CanvasHud({
  viewportMode,
  activeTool,
  objects,
  selectedIds,
  calibratingManual,
  manualPoints,
  reanchoringObjectId,
  acquireAirspaceLock,
  releaseAirspaceLock,
  onSelectIds,
  onCreateObject,
  onMoveHandle,
  onPromoteArrowMidpoint,
  onDragSelectedDelta,
  onUpdateText,
  onPlaceManualPoint,
  onReanchorAt,
  onReturnToSelect,
}: CanvasHudProps) {
  const { t } = useI18n();
  const hudRef = useRef<HTMLDivElement | null>(null);
  const inlineInputRef = useRef<HTMLInputElement | null>(null);

  const [dragStart, setDragStart] = useState<NormPoint | null>(null);
  const [dragCur, setDragCur] = useState<NormPoint | null>(null);
  const [polyPoints, setPolyPoints] = useState<NormPoint[]>([]);
  const [marquee, setMarquee] = useState<{
    x: number;
    y: number;
    w: number;
    h: number;
  } | null>(null);
  const [inlineText, setInlineText] = useState<InlineTextState | null>(null);

  const activeHandleDragRef = useRef<{
    id: string;
    handleIndex: number;
  } | null>(null);
  const moveSelectedDragRef = useRef<{
    lastX: number;
    lastY: number;
    coalesceKey: string;
  } | null>(null);

  const isChildHwnd = viewportMode === "child_hwnd_fallback";
  const selectedSet = new Set(selectedIds);

  useEffect(() => {
    if (inlineText && inlineInputRef.current) {
      inlineInputRef.current.focus();
      inlineInputRef.current.select();
    }
  }, [inlineText]);

  // Airspace lock for inline text editor when in child_hwnd_fallback
  useEffect(() => {
    if (isChildHwnd && inlineText) {
      acquireAirspaceLock?.("inlineTextModal");
    } else {
      releaseAirspaceLock?.("inlineTextModal");
    }
    return () => {
      releaseAirspaceLock?.("inlineTextModal");
    };
  }, [isChildHwnd, inlineText, acquireAirspaceLock, releaseAirspaceLock]);

  // Cancel multi-click poly when switching tools
  useEffect(() => {
    setPolyPoints([]);
    setDragStart(null);
    setDragCur(null);
  }, [activeTool]);

  const finishPoly = useCallback(async () => {
    if (activeTool !== "zone_polygon" && activeTool !== "connected_line") return;
    const minPts = activeTool === "zone_polygon" ? 3 : 2;
    if (polyPoints.length >= minPts) {
      await onCreateObject(activeTool, { points: polyPoints });
    }
    setPolyPoints([]);
    setDragCur(null);
  }, [activeTool, onCreateObject, polyPoints]);

  // Keyboard Enter to finish polygon/connected line, Esc to cancel
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (inlineText) return;
      if (e.key === "Enter" && polyPoints.length > 0) {
        e.preventDefault();
        void finishPoly();
      } else if (e.key === "Escape") {
        if (polyPoints.length > 0) {
          e.preventDefault();
          setPolyPoints([]);
        } else if (activeTool !== "select") {
          onReturnToSelect();
        }
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [activeTool, finishPoly, inlineText, onReturnToSelect, polyPoints.length]);

  const toNorm = (clientX: number, clientY: number): NormPoint => {
    const el = hudRef.current;
    if (!el) return { x: 0.5, y: 0.5 };
    const r = el.getBoundingClientRect();
    return {
      x: Math.max(0, Math.min(1, (clientX - r.left) / Math.max(1, r.width))),
      y: Math.max(0, Math.min(1, (clientY - r.top) / Math.max(1, r.height))),
    };
  };

  const distPx = (a: NormPoint, b: NormPoint): number => {
    const el = hudRef.current;
    const w = el ? el.clientWidth : 1280;
    const h = el ? el.clientHeight : 720;
    return Math.hypot((a.x - b.x) * w, (a.y - b.y) * h);
  };

  const hitTestObjects = (pt: NormPoint): GraphicObjectItem | null => {
    for (let i = objects.length - 1; i >= 0; --i) {
      const o = objects[i];
      if (!o.is_visible) continue;
      const padX = 0.015;
      const padY = 0.02;
      if (
        pt.x >= o.bounds.x - padX &&
        pt.x <= o.bounds.x + o.bounds.w + padX &&
        pt.y >= o.bounds.y - padY &&
        pt.y <= o.bounds.y + o.bounds.h + padY
      ) {
        return o;
      }
    }
    return null;
  };

  const handlePointerDown = async (e: React.PointerEvent<HTMLDivElement>) => {
    if (e.button !== 0 || inlineText) return;
    const pt = toNorm(e.clientX, e.clientY);

    // 1. 4-Point Manual Calibration mode
    if (calibratingManual) {
      const nextIdx = manualPoints.length < 4 ? manualPoints.length : 0;
      onPlaceManualPoint(nextIdx, pt.x, pt.y);
      return;
    }

    // 2. Re-Anchor mode
    if (reanchoringObjectId) {
      onReanchorAt(reanchoringObjectId, pt.x, pt.y);
      return;
    }

    // 3. Inline Text Callout creation
    if (activeTool === "text_callout") {
      setInlineText({ mode: "create", x: pt.x, y: pt.y, value: "" });
      return;
    }

    // 4. Multi-click tools (ZonePolygon / ConnectedLine)
    if (activeTool === "zone_polygon" || activeTool === "connected_line") {
      setPolyPoints((prev) => [...prev, pt]);
      setDragCur(pt);
      return;
    }

    // 5. Select mode: check handles (10px) -> midpoint arrow bend (12px) -> hit object -> marquee
    if (activeTool === "select") {
      for (const obj of objects) {
        if (!selectedSet.has(obj.id)) continue;
        for (let hi = 0; hi < obj.handles.length; ++hi) {
          if (distPx(pt, obj.handles[hi]) <= 10) {
            e.currentTarget.setPointerCapture(e.pointerId);
            activeHandleDragRef.current = { id: obj.id, handleIndex: hi };
            return;
          }
        }
        if (obj.midpointHandle && distPx(pt, obj.midpointHandle) <= 12) {
          e.currentTarget.setPointerCapture(e.pointerId);
          const newIdx = await onPromoteArrowMidpoint(obj.id, pt.x, pt.y);
          if (newIdx >= 0) {
            activeHandleDragRef.current = { id: obj.id, handleIndex: newIdx };
          }
          return;
        }
      }

      const hit = hitTestObjects(pt);
      if (hit) {
        if (e.shiftKey) {
          const next = selectedSet.has(hit.id)
            ? selectedIds.filter((id) => id !== hit.id)
            : [...selectedIds, hit.id];
          onSelectIds(next);
        } else if (!selectedSet.has(hit.id)) {
          onSelectIds([hit.id]);
        }
        e.currentTarget.setPointerCapture(e.pointerId);
        moveSelectedDragRef.current = {
          lastX: pt.x,
          lastY: pt.y,
          coalesceKey: `move_${Date.now()}`,
        };
        return;
      }

      // Start marquee selection box
      if (!e.shiftKey) onSelectIds([]);
      e.currentTarget.setPointerCapture(e.pointerId);
      setDragStart(pt);
      setDragCur(pt);
      setMarquee({ x: pt.x, y: pt.y, w: 0, h: 0 });
      return;
    }

    // 6. Drag-to-place drawing tools (Ring, Spotlight, Arrow, Ruler, Offside, Magnifier)
    e.currentTarget.setPointerCapture(e.pointerId);
    setDragStart(pt);
    setDragCur(pt);
  };

  const handlePointerMove = (e: React.PointerEvent<HTMLDivElement>) => {
    const pt = toNorm(e.clientX, e.clientY);

    if (activeHandleDragRef.current) {
      const { id, handleIndex } = activeHandleDragRef.current;
      onMoveHandle(id, handleIndex, pt.x, pt.y, false);
      return;
    }

    if (moveSelectedDragRef.current) {
      const dx = pt.x - moveSelectedDragRef.current.lastX;
      const dy = pt.y - moveSelectedDragRef.current.lastY;
      moveSelectedDragRef.current.lastX = pt.x;
      moveSelectedDragRef.current.lastY = pt.y;
      if (Math.abs(dx) > 0.0005 || Math.abs(dy) > 0.0005) {
        onDragSelectedDelta(dx, dy, moveSelectedDragRef.current.coalesceKey);
      }
      return;
    }

    if (polyPoints.length > 0) {
      setDragCur(pt);
      return;
    }

    if (dragStart) {
      setDragCur(pt);
      if (activeTool === "select") {
        setMarquee({
          x: Math.min(dragStart.x, pt.x),
          y: Math.min(dragStart.y, pt.y),
          w: Math.abs(pt.x - dragStart.x),
          h: Math.abs(pt.y - dragStart.y),
        });
      }
    }
  };

  const handlePointerUp = async (e: React.PointerEvent<HTMLDivElement>) => {
    const pt = toNorm(e.clientX, e.clientY);
    try {
      e.currentTarget.releasePointerCapture(e.pointerId);
    } catch {
      // Ignore
    }

    if (activeHandleDragRef.current) {
      const { id, handleIndex } = activeHandleDragRef.current;
      activeHandleDragRef.current = null;
      onMoveHandle(id, handleIndex, pt.x, pt.y, true);
      return;
    }

    if (moveSelectedDragRef.current) {
      moveSelectedDragRef.current = null;
      return;
    }

    if (dragStart && activeTool === "select" && marquee) {
      const hitIds = objects
        .filter((o) => {
          if (!o.is_visible) return false;
          const cx = o.bounds.x + o.bounds.w * 0.5;
          const cy = o.bounds.y + o.bounds.h * 0.5;
          return (
            cx >= marquee.x &&
            cx <= marquee.x + marquee.w &&
            cy >= marquee.y &&
            cy <= marquee.y + marquee.h
          );
        })
        .map((o) => o.id);
      if (hitIds.length > 0) {
        onSelectIds(hitIds);
      }
      setMarquee(null);
      setDragStart(null);
      setDragCur(null);
      return;
    }

    if (dragStart && activeTool !== "select") {
      const s = dragStart;
      setDragStart(null);
      setDragCur(null);

      if (activeTool === "player_ring" || activeTool === "spotlight") {
        await onCreateObject(activeTool, { x: s.x, y: s.y });
      } else if (activeTool === "offside_line") {
        await onCreateObject(activeTool, { x: pt.x, y: pt.y });
      } else if (activeTool === "arrow_path" || activeTool === "ruler_measure") {
        const d = Math.hypot(pt.x - s.x, pt.y - s.y);
        const endPt = d > 0.015 ? pt : { x: Math.min(0.95, s.x + 0.14), y: s.y };
        await onCreateObject(activeTool, {
          x1: s.x,
          y1: s.y,
          x2: endPt.x,
          y2: endPt.y,
        });
      } else if (activeTool === "magnifier") {
        const d = Math.hypot(pt.x - s.x, pt.y - s.y);
        await onCreateObject("magnifier", {
          x: s.x,
          y: s.y,
          displayX: d > 0.03 ? pt.x : s.x,
          displayY: d > 0.03 ? pt.y : s.y,
          radiusNorm: 0.09,
          zoomFactor: 2.2,
        });
      }
    }
  };

  const handleDoubleClick = (e: React.MouseEvent<HTMLDivElement>) => {
    if (polyPoints.length > 0) {
      void finishPoly();
      return;
    }
    const pt = toNorm(e.clientX, e.clientY);
    const hit = hitTestObjects(pt);
    if (hit && hit.object_type === "text_callout") {
      setInlineText({
        mode: "edit",
        objectId: hit.id,
        x: hit.bounds.x + hit.bounds.w * 0.5,
        y: hit.bounds.y + hit.bounds.h * 0.5,
        value: String(hit.geometry.text ?? ""),
      });
    }
  };

  const commitInlineText = async () => {
    if (!inlineText) return;
    const textVal = inlineText.value.trim();
    const cur = inlineText;
    setInlineText(null);
    if (!textVal) return;

    if (cur.mode === "create") {
      await onCreateObject("text_callout", {
        x: cur.x,
        y: cur.y,
        text: textVal,
      });
    } else if (cur.objectId) {
      onUpdateText(cur.objectId, textVal);
    }
  };

  const cursorClass =
    calibratingManual || reanchoringObjectId
      ? "cursor-crosshair"
      : activeTool === "select"
      ? "cursor-default"
      : "cursor-crosshair";

  return (
    <div
      ref={hudRef}
      onPointerDown={(e) => void handlePointerDown(e)}
      onPointerMove={handlePointerMove}
      onPointerUp={(e) => void handlePointerUp(e)}
      onDoubleClick={handleDoubleClick}
      className={`absolute inset-0 z-10 select-none ${cursorClass} ${
        isChildHwnd ? "pointer-events-none" : "pointer-events-auto"
      }`}
    >
      {/* Transparent Vector SVG Layer (Selection Outlines, 6px Handles, Bezier Midpoints, Live Ghosts) */}
      {!isChildHwnd && (
        <svg
          className="h-full w-full overflow-visible"
          viewBox="0 0 1000 1000"
          preserveAspectRatio="none"
        >
          {/* Selected objects bounding boxes + 6px handles + straight arrow midpoint promo handle */}
          {objects.map((obj) => {
            if (!obj.is_visible) return null;
            const isSel = selectedSet.has(obj.id);
            if (!isSel) return null;

            return (
              <g key={obj.id}>
                <rect
                  x={obj.bounds.x * 1000}
                  y={obj.bounds.y * 1000}
                  width={Math.max(4, obj.bounds.w * 1000)}
                  height={Math.max(4, obj.bounds.h * 1000)}
                  fill="none"
                  stroke="#f8b4cb"
                  strokeWidth="1.5"
                  strokeDasharray="6 4"
                  vectorEffect="non-scaling-stroke"
                />
                {obj.handles.map((h, idx) => (
                  <circle
                    key={idx}
                    cx={h.x * 1000}
                    cy={h.y * 1000}
                    r="6"
                    fill="#ffffff"
                    stroke="#5b4ce6"
                    strokeWidth="2"
                    vectorEffect="non-scaling-stroke"
                  />
                ))}
                {obj.midpointHandle && (
                  <circle
                    cx={obj.midpointHandle.x * 1000}
                    cy={obj.midpointHandle.y * 1000}
                    r="5"
                    fill="#fbbf24"
                    stroke="#0f1012"
                    strokeWidth="1.5"
                    vectorEffect="non-scaling-stroke"
                  />
                )}
              </g>
            );
          })}

          {/* 4-Point Manual Calibration Markers */}
          {calibratingManual &&
            manualPoints.map((p, idx) => (
              <g key={`calib_${idx}`}>
                <circle
                  cx={p.x * 1000}
                  cy={p.y * 1000}
                  r="7"
                  fill="#34d399"
                  stroke="#0f1012"
                  strokeWidth="2"
                  vectorEffect="non-scaling-stroke"
                />
              </g>
            ))}

          {/* Marquee Selection Box */}
          {marquee && (
            <rect
              x={marquee.x * 1000}
              y={marquee.y * 1000}
              width={marquee.w * 1000}
              height={marquee.h * 1000}
              fill="rgba(91, 76, 230, 0.16)"
              stroke="#5b4ce6"
              strokeWidth="1.5"
              strokeDasharray="5 3"
              vectorEffect="non-scaling-stroke"
            />
          )}

          {/* Live Ghost Previews while Dragging / Multi-Clicking */}
          {dragStart && dragCur && activeTool !== "select" && (
            <>
              {(activeTool === "arrow_path" ||
                activeTool === "ruler_measure" ||
                activeTool === "magnifier") && (
                <line
                  x1={dragStart.x * 1000}
                  y1={dragStart.y * 1000}
                  x2={dragCur.x * 1000}
                  y2={dragCur.y * 1000}
                  stroke="#f8b4cb"
                  strokeWidth="2"
                  strokeDasharray="6 4"
                  vectorEffect="non-scaling-stroke"
                />
              )}
              {(activeTool === "player_ring" ||
                activeTool === "spotlight" ||
                activeTool === "magnifier") && (
                <circle
                  cx={dragCur.x * 1000}
                  cy={dragCur.y * 1000}
                  r={activeTool === "magnifier" ? "55" : "32"}
                  fill="rgba(248, 180, 203, 0.12)"
                  stroke="#f8b4cb"
                  strokeWidth="2"
                  strokeDasharray="5 4"
                  vectorEffect="non-scaling-stroke"
                />
              )}
              {activeTool === "offside_line" && (
                <line
                  x1={dragCur.x * 1000}
                  y1={0}
                  x2={dragCur.x * 1000}
                  y2={1000}
                  stroke="#f87171"
                  strokeWidth="2"
                  strokeDasharray="8 4"
                  vectorEffect="non-scaling-stroke"
                />
              )}
            </>
          )}

          {/* Multi-Click ZonePolygon / ConnectedLine Rubber-Band Ghost */}
          {polyPoints.length > 0 && (
            <polyline
              points={[...polyPoints, ...(dragCur ? [dragCur] : [])]
                .map((p) => `${p.x * 1000},${p.y * 1000}`)
                .join(" ")}
              fill={
                activeTool === "zone_polygon"
                  ? "rgba(91, 76, 230, 0.16)"
                  : "none"
              }
              stroke="#f8b4cb"
              strokeWidth="2"
              strokeDasharray="6 4"
              vectorEffect="non-scaling-stroke"
            />
          )}
        </svg>
      )}

      {/* Floating Inline Canvas Text Editor */}
      {inlineText && (
        <div
          className="pointer-events-auto absolute z-40"
          style={{
            left: `${(inlineText.x * 100).toFixed(1)}%`,
            top: `${(inlineText.y * 100).toFixed(1)}%`,
            transform: "translate(-50%, -50%)",
          }}
          onPointerDown={(e) => e.stopPropagation()}
        >
          <input
            ref={inlineInputRef}
            type="text"
            value={inlineText.value}
            onChange={(e) =>
              setInlineText((prev) =>
                prev ? { ...prev, value: e.target.value } : null
              )
            }
            onKeyDown={(e) => {
              if (e.key === "Enter") {
                e.preventDefault();
                void commitInlineText();
              } else if (e.key === "Escape") {
                e.preventDefault();
                setInlineText(null);
              }
            }}
            onBlur={() => void commitInlineText()}
            placeholder={t("telestration.callout_placeholder")}
            aria-label={t("telestration.callout_placeholder")}
            className="rl-glass rounded-lg px-2.5 py-1 text-xs font-semibold outline-none ring-2 ring-(--rl-accent)"
            style={{ color: "var(--rl-text-primary)" }}
          />
        </div>
      )}

      {/* Bottom Interactive Instruction Pill (4-Point Calibration, Re-Anchor, or Polygon) */}
      {(calibratingManual || reanchoringObjectId || polyPoints.length > 0) && (
        <div className="pointer-events-none absolute inset-x-0 top-3 z-30 flex justify-center">
          <div className="rl-glass rounded-full px-3.5 py-1 text-xs font-semibold">
            {calibratingManual
              ? `${t("pitch_mode.manual_4pt")}: ${Math.min(
                  4,
                  manualPoints.length + 1
                )}/4`
              : reanchoringObjectId
              ? t("telestration.reanchor_prompt")
              : `${polyPoints.length} pts - Enter / Double-click to finish, Esc to cancel`}
          </div>
        </div>
      )}
    </div>
  );
}
