import { useCallback, useEffect, useRef, useState } from "react";
import type {
  EditorToolId,
  GraphicObjectItem,
  NormPoint,
  VideoContentRect,
  ViewportCompositionMode,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

export interface CanvasHudProps {
  viewportMode: ViewportCompositionMode;
  activeTool: EditorToolId;
  objects: GraphicObjectItem[];
  selectedIds: string[];
  videoContentRect: VideoContentRect;
  stageSize: { width: number; height: number };
  calibratingManual: boolean;
  manualPoints: NormPoint[];
  reanchoringObjectId: string | null;
  acquireAirspaceLock?: (id: string) => void;
  releaseAirspaceLock?: (id: string) => void;
  onSelectIds: (ids: string[]) => void;
  onCreateObject: (
    type: Exclude<EditorToolId, "select">,
    coords: Record<string, unknown>
  ) => Promise<string | null>;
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
  onRotateObject: (id: string, rotationDeg: number, coalesceKey: string) => void;
  onScaleObject: (id: string, sx: number, sy: number, coalesceKey: string) => void;
  onCommitObjectDrag?: () => void;
  onUpdateText: (id: string, text: string) => void;
  onEditingTextChange?: (objectId: string | null) => void;
  onPlaceManualPoint: (index: number, x: number, y: number) => void;
  onReanchorAt: (objectId: string, x: number, y: number) => void;
  onReturnToSelect: () => void;
}

interface InlineTextState {
  objectId: string;
  x: number;
  y: number;
  value: string;
  initialValue: string;
}

type ResizeHandleKind = "nw" | "n" | "ne" | "e" | "se" | "s" | "sw" | "w";

const MULTI_POINT_TYPES = new Set([
  "zone_polygon",
  "arrow_path",
  "ruler_measure",
  "connected_line",
]);

const LINEAR_GIZMO_TYPES = new Set([
  "arrow_path",
  "ruler_measure",
  "connected_line",
]);

function distToSegment(
  px: number,
  py: number,
  ax: number,
  ay: number,
  bx: number,
  by: number
): number {
  const vx = bx - ax;
  const vy = by - ay;
  const lenSq = vx * vx + vy * vy;
  if (lenSq < 1e-4) return Math.hypot(px - ax, py - ay);
  const t = Math.max(0, Math.min(1, ((px - ax) * vx + (py - ay) * vy) / lenSq));
  return Math.hypot(px - (ax + t * vx), py - (ay + t * vy));
}

function rotatePoint(
  px: number,
  py: number,
  cx: number,
  cy: number,
  deg: number
): { x: number; y: number } {
  if (Math.abs(deg) < 0.01) return { x: px, y: py };
  const rad = (deg * Math.PI) / 180;
  const cs = Math.cos(rad);
  const sn = Math.sin(rad);
  const dx = px - cx;
  const dy = py - cy;
  return {
    x: cx + dx * cs - dy * sn,
    y: cy + dx * sn + dy * cs,
  };
}

export function CanvasHud({
  viewportMode,
  activeTool,
  objects,
  selectedIds,
  videoContentRect,
  stageSize,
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
  onRotateObject,
  onScaleObject,
  onCommitObjectDrag,
  onUpdateText,
  onEditingTextChange,
  onPlaceManualPoint,
  onReanchorAt,
  onReturnToSelect,
}: CanvasHudProps) {
  const { t } = useI18n();
  const hudRef = useRef<HTMLDivElement | null>(null);
  const inlineInputRef = useRef<HTMLTextAreaElement | null>(null);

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
  const [draggingHandleId, setDraggingHandleId] = useState<string | null>(null);
  const [liveRotPill, setLiveRotPill] = useState<{
    x: number;
    y: number;
    deg: number;
  } | null>(null);

  const activeHandleDragRef = useRef<{
    id: string;
    handleIndex: number;
  } | null>(null);
  const activeRotateDragRef = useRef<{
    id: string;
    cx: number;
    cy: number;
    startAngleDeg: number;
    initialRotDeg: number;
    coalesceKey: string;
  } | null>(null);
  const activeResizeDragRef = useRef<{
    id: string;
    kind: ResizeHandleKind;
    cx: number;
    cy: number;
    lastDistX: number;
    lastDistY: number;
    coalesceKey: string;
  } | null>(null);
  const moveSelectedDragRef = useRef<{
    lastX: number;
    lastY: number;
    coalesceKey: string;
  } | null>(null);

  const isChildHwnd = viewportMode === "child_hwnd_fallback";
  const selectedSet = new Set(selectedIds);

  const stageW = Math.max(1, Math.round(stageSize.width));
  const stageH = Math.max(1, Math.round(stageSize.height));

  // Map normalized video UV [0..1] -> 1:1 CSS pixels inside the stage container
  const toStagePx = useCallback(
    (pt: NormPoint): { x: number; y: number } => ({
      x: videoContentRect.x + pt.x * videoContentRect.width,
      y: videoContentRect.y + pt.y * videoContentRect.height,
    }),
    [videoContentRect]
  );

  // Map client pointer -> normalized video UV [0..1] strictly within videoContentRect
  const toNorm = useCallback(
    (clientX: number, clientY: number): NormPoint => {
      const el = hudRef.current;
      if (!el) return { x: 0.5, y: 0.5 };
      const r = el.getBoundingClientRect();
      const sx = clientX - r.left;
      const sy = clientY - r.top;
      return {
        x: Math.max(
          0,
          Math.min(1, (sx - videoContentRect.x) / Math.max(1, videoContentRect.width))
        ),
        y: Math.max(
          0,
          Math.min(1, (sy - videoContentRect.y) / Math.max(1, videoContentRect.height))
        ),
      };
    },
    [videoContentRect]
  );

  const toLocalStagePx = useCallback(
    (clientX: number, clientY: number): { x: number; y: number } => {
      const el = hudRef.current;
      if (!el) return { x: 0, y: 0 };
      const r = el.getBoundingClientRect();
      return { x: clientX - r.left, y: clientY - r.top };
    },
    []
  );

  const inlineObjectId = inlineText?.objectId ?? null;
  const onEditingTextChangeRef = useRef(onEditingTextChange);
  onEditingTextChangeRef.current = onEditingTextChange;

  useEffect(() => {
    onEditingTextChangeRef.current?.(inlineObjectId);
  }, [inlineObjectId]);

  useEffect(() => {
    if (inlineObjectId && inlineInputRef.current) {
      inlineInputRef.current.focus();
      inlineInputRef.current.select();
    }
  }, [inlineObjectId]);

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

  const getObjectBoxPx = useCallback(
    (obj: GraphicObjectItem) => {
      const p0 = toStagePx({ x: obj.bounds.x, y: obj.bounds.y });
      const w = Math.max(16, obj.bounds.w * videoContentRect.width);
      const h = Math.max(16, obj.bounds.h * videoContentRect.height);
      const cx = p0.x + w * 0.5;
      const cy = p0.y + h * 0.5;
      const rotDeg = Number(obj.rotation_deg ?? 0);
      return { x: p0.x, y: p0.y, w, h, cx, cy, rotDeg };
    },
    [toStagePx, videoContentRect.height, videoContentRect.width]
  );

  const hitTestObjects = (stagePt: { x: number; y: number }): GraphicObjectItem | null => {
    for (let i = objects.length - 1; i >= 0; --i) {
      const o = objects[i];
      if (!o.is_visible) continue;
      if (o.object_type === "offside_line") {
        const box = getObjectBoxPx(o);
        const lineX = box.cx;
        const yTop = videoContentRect.y + 8;
        const yBot = videoContentRect.y + videoContentRect.height - 8;
        if (
          Math.abs(stagePt.x - lineX) <= 14 &&
          stagePt.y >= yTop - 8 &&
          stagePt.y <= yBot + 8
        ) {
          return o;
        }
        continue;
      }
      if (LINEAR_GIZMO_TYPES.has(o.object_type) && o.handles.length >= 2) {
        const pts = o.handles.map((h) => toStagePx(h));
        let minDist = Infinity;
        for (let k = 0; k < pts.length - 1; ++k) {
          minDist = Math.min(
            minDist,
            distToSegment(stagePt.x, stagePt.y, pts[k].x, pts[k].y, pts[k + 1].x, pts[k + 1].y)
          );
        }
        if (minDist <= 14) {
          return o;
        }
        continue;
      }
      const box = getObjectBoxPx(o);
      const local = rotatePoint(stagePt.x, stagePt.y, box.cx, box.cy, -box.rotDeg);
      const pad = 10;
      if (
        local.x >= box.x - pad &&
        local.x <= box.x + box.w + pad &&
        local.y >= box.y - pad &&
        local.y <= box.y + box.h + pad
      ) {
        return o;
      }
    }
    return null;
  };

  const handlePointerDown = async (e: React.PointerEvent<HTMLDivElement>) => {
    if (e.button !== 0 || inlineText) return;
    const pt = toNorm(e.clientX, e.clientY);
    const stagePt = toLocalStagePx(e.clientX, e.clientY);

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

    // 3. Single-click Text Callout creation (immediately visible + focused inline edit!)
    if (activeTool === "text_callout") {
      const defaultText = t("text_tool.default_text");
      const newId = await onCreateObject("text_callout", {
        x: pt.x,
        y: pt.y,
        text: defaultText,
      });
      if (newId) {
        setInlineText({
          objectId: newId,
          x: pt.x,
          y: pt.y,
          value: defaultText,
          initialValue: defaultText,
        });
      }
      onReturnToSelect();
      return;
    }

    // 4. Multi-click tools (ZonePolygon / ConnectedLine)
    if (activeTool === "zone_polygon" || activeTool === "connected_line") {
      setPolyPoints((prev) => [...prev, pt]);
      setDragCur(pt);
      return;
    }

    // 5. Select mode: check tool-specific handles -> object hit -> marquee
    if (activeTool === "select") {
      for (const obj of objects) {
        if (!selectedSet.has(obj.id)) continue;
        const box = getObjectBoxPx(obj);
        const isLinear = LINEAR_GIZMO_TYPES.has(obj.object_type);
        const isOffside = obj.object_type === "offside_line";

        // 5a. Direct vertex / endpoint / midpoint handles for multi-point shapes (including linear tools & zone_polygon)
        if (MULTI_POINT_TYPES.has(obj.object_type)) {
          for (let hi = 0; hi < obj.handles.length; ++hi) {
            const hp = toStagePx(obj.handles[hi]);
            if (Math.hypot(stagePt.x - hp.x, stagePt.y - hp.y) <= 11) {
              e.currentTarget.setPointerCapture(e.pointerId);
              activeHandleDragRef.current = { id: obj.id, handleIndex: hi };
              setDraggingHandleId(obj.id);
              return;
            }
          }
          if (obj.midpointHandle) {
            const mp = toStagePx(obj.midpointHandle);
            if (Math.hypot(stagePt.x - mp.x, stagePt.y - mp.y) <= 11) {
              e.currentTarget.setPointerCapture(e.pointerId);
              const newIdx = await onPromoteArrowMidpoint(obj.id, pt.x, pt.y);
              if (newIdx >= 0) {
                activeHandleDragRef.current = { id: obj.id, handleIndex: newIdx };
                setDraggingHandleId(obj.id);
              }
              return;
            }
          }
        }

        // Linear tools & Offside line do NOT have an 8-handle bounding box or rotation stalk
        if (isLinear || isOffside) {
          continue;
        }

        // 5b. Rotation handle (24px top stalk, flipping to bottom stalk if box.y < 36px)
        const flipRotBottom = box.y < 36;
        const rotHandleLocalY = flipRotBottom ? box.y + box.h + 24 : box.y - 24;
        const rotHandlePos = rotatePoint(box.cx, rotHandleLocalY, box.cx, box.cy, box.rotDeg);
        if (Math.hypot(stagePt.x - rotHandlePos.x, stagePt.y - rotHandlePos.y) <= 11) {
          e.currentTarget.setPointerCapture(e.pointerId);
          const startAngleDeg =
            (Math.atan2(stagePt.y - box.cy, stagePt.x - box.cx) * 180) / Math.PI;
          activeRotateDragRef.current = {
            id: obj.id,
            cx: box.cx,
            cy: box.cy,
            startAngleDeg,
            initialRotDeg: box.rotDeg,
            coalesceKey: `rot_gizmo_${obj.id}_${Date.now()}`,
          };
          setLiveRotPill({ x: stagePt.x, y: stagePt.y - 24, deg: box.rotDeg });
          return;
        }

        // 5c. 8 Resize/Scale handles around bounding frame (area/shape tools only)
        const resizeHandles: Array<{ kind: ResizeHandleKind; lx: number; ly: number }> = [
          { kind: "nw", lx: box.x, ly: box.y },
          { kind: "n", lx: box.cx, ly: box.y },
          { kind: "ne", lx: box.x + box.w, ly: box.y },
          { kind: "e", lx: box.x + box.w, ly: box.cy },
          { kind: "se", lx: box.x + box.w, ly: box.y + box.h },
          { kind: "s", lx: box.cx, ly: box.y + box.h },
          { kind: "sw", lx: box.x, ly: box.y + box.h },
          { kind: "w", lx: box.x, ly: box.cy },
        ];
        for (const rh of resizeHandles) {
          const wp = rotatePoint(rh.lx, rh.ly, box.cx, box.cy, box.rotDeg);
          if (Math.hypot(stagePt.x - wp.x, stagePt.y - wp.y) <= 9) {
            e.currentTarget.setPointerCapture(e.pointerId);
            activeResizeDragRef.current = {
              id: obj.id,
              kind: rh.kind,
              cx: box.cx,
              cy: box.cy,
              lastDistX: Math.max(8, Math.abs(stagePt.x - box.cx)),
              lastDistY: Math.max(8, Math.abs(stagePt.y - box.cy)),
              coalesceKey: `scale_gizmo_${obj.id}_${Date.now()}`,
            };
            return;
          }
        }
      }

      const hit = hitTestObjects(stagePt);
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
    const stagePt = toLocalStagePx(e.clientX, e.clientY);

    if (activeRotateDragRef.current) {
      const r = activeRotateDragRef.current;
      const curAngleDeg =
        (Math.atan2(stagePt.y - r.cy, stagePt.x - r.cx) * 180) / Math.PI;
      let nextDeg = r.initialRotDeg + (curAngleDeg - r.startAngleDeg);
      while (nextDeg > 180) nextDeg -= 360;
      while (nextDeg < -180) nextDeg += 360;
      if (e.shiftKey) {
        nextDeg = Math.round(nextDeg / 15) * 15;
      } else {
        nextDeg = Math.round(nextDeg * 2) / 2;
      }
      setLiveRotPill({ x: stagePt.x, y: stagePt.y - 26, deg: nextDeg });
      onRotateObject(r.id, nextDeg, r.coalesceKey);
      return;
    }

    if (activeResizeDragRef.current) {
      const rs = activeResizeDragRef.current;
      const curDistX = Math.max(8, Math.abs(stagePt.x - rs.cx));
      const curDistY = Math.max(8, Math.abs(stagePt.y - rs.cy));
      let sx = 1;
      let sy = 1;
      const isCorner =
        rs.kind === "nw" || rs.kind === "ne" || rs.kind === "se" || rs.kind === "sw";
      if (rs.kind === "e" || rs.kind === "w") {
        sx = curDistX / rs.lastDistX;
      } else if (rs.kind === "n" || rs.kind === "s") {
        sy = curDistY / rs.lastDistY;
      } else if (isCorner) {
        sx = curDistX / rs.lastDistX;
        sy = curDistY / rs.lastDistY;
        if (e.shiftKey) {
          const avg = 0.5 * (sx + sy);
          sx = avg;
          sy = avg;
        }
      }
      if (Math.abs(sx - 1) > 0.015 || Math.abs(sy - 1) > 0.015) {
        rs.lastDistX = curDistX;
        rs.lastDistY = curDistY;
        onScaleObject(rs.id, sx, sy, rs.coalesceKey);
      }
      return;
    }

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

    if (activeRotateDragRef.current) {
      activeRotateDragRef.current = null;
      setLiveRotPill(null);
      onCommitObjectDrag?.();
      return;
    }

    if (activeResizeDragRef.current) {
      activeResizeDragRef.current = null;
      onCommitObjectDrag?.();
      return;
    }

    if (activeHandleDragRef.current) {
      const { id, handleIndex } = activeHandleDragRef.current;
      activeHandleDragRef.current = null;
      setDraggingHandleId(null);
      onMoveHandle(id, handleIndex, pt.x, pt.y, true);
      return;
    }

    if (moveSelectedDragRef.current) {
      moveSelectedDragRef.current = null;
      onCommitObjectDrag?.();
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
    const stagePt = toLocalStagePx(e.clientX, e.clientY);
    const hit = hitTestObjects(stagePt);
    if (hit && hit.object_type === "text_callout") {
      const curVal = String(hit.geometry.text ?? "");
      setInlineText({
        objectId: hit.id,
        x: hit.bounds.x + hit.bounds.w * 0.5,
        y: hit.bounds.y + hit.bounds.h * 0.5,
        value: curVal,
        initialValue: curVal,
      });
    }
  };

  const commitInlineText = () => {
    if (!inlineText) return;
    const textVal = inlineText.value.trim();
    const cur = inlineText;
    setInlineText(null);
    if (textVal) {
      onUpdateText(cur.objectId, textVal);
    }
  };

  const cancelInlineText = () => {
    if (!inlineText) return;
    const cur = inlineText;
    setInlineText(null);
    if (cur.initialValue !== cur.value) {
      onUpdateText(cur.objectId, cur.initialValue);
    }
  };

  const cursorClass =
    calibratingManual || reanchoringObjectId
      ? "cursor-crosshair"
      : activeTool === "text_callout"
      ? "cursor-text"
      : activeTool === "select"
      ? "cursor-default"
      : "cursor-crosshair";

  const inlineStagePos = inlineText ? toStagePx({ x: inlineText.x, y: inlineText.y }) : null;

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
      {/* True 1:1 CSS Pixel Vector SVG Layer (clipped cleanly to stage; zero header bleed) */}
      {!isChildHwnd && stageW > 1 && stageH > 1 && (
        <svg
          width={stageW}
          height={stageH}
          viewBox={`0 0 ${stageW} ${stageH}`}
          className="h-full w-full overflow-hidden"
        >
          <defs>
            <filter id="rl-gizmo-shadow" x="-20%" y="-20%" width="140%" height="140%">
              <feDropShadow dx="0" dy="1" stdDeviation="1.5" floodColor="#000000" floodOpacity="0.55" />
            </filter>
          </defs>

          {/* Tool-Specific Selection Gizmos */}
          {objects.map((obj) => {
            if (!obj.is_visible || !selectedSet.has(obj.id)) return null;
            if (inlineText?.objectId === obj.id) return null;

            // 1. Linear / Multi-Point Tools: ONLY crisp 10px endpoint/vertex circles + curve handle (NO cluttering 8-handle box!)
            if (LINEAR_GIZMO_TYPES.has(obj.object_type)) {
              const handlePts = obj.handles.map((h) => toStagePx(h));
              const isCurvedArrow =
                obj.object_type === "arrow_path" && handlePts.length === 3;
              return (
                <g key={obj.id}>
                  {/* Subtle 1px dashed curve guide while dragging curved arrow handle */}
                  {isCurvedArrow && draggingHandleId === obj.id && (
                    <polyline
                      points={`${handlePts[0].x.toFixed(1)},${handlePts[0].y.toFixed(1)} ${handlePts[1].x.toFixed(1)},${handlePts[1].y.toFixed(1)} ${handlePts[2].x.toFixed(1)},${handlePts[2].y.toFixed(1)}`}
                      fill="none"
                      stroke="#fbbf24"
                      strokeWidth="1"
                      strokeDasharray="4 3"
                      strokeOpacity="0.85"
                    />
                  )}

                  {handlePts.map((hp, idx) => {
                    const isCurveControl = isCurvedArrow && idx === 1;
                    return (
                      <circle
                        key={`v_${idx}`}
                        cx={hp.x}
                        cy={hp.y}
                        r="5"
                        fill={isCurveControl ? "#fbbf24" : "#ffffff"}
                        stroke={isCurveControl ? "#0f1012" : "#5b4ce6"}
                        strokeWidth={isCurveControl ? "1.6" : "2"}
                        filter="url(#rl-gizmo-shadow)"
                      />
                    );
                  })}

                  {/* Straight Arrow Midpoint Curve Promotion Handle */}
                  {obj.midpointHandle && (() => {
                    const mp = toStagePx(obj.midpointHandle);
                    return (
                      <circle
                        cx={mp.x}
                        cy={mp.y}
                        r="5"
                        fill="#fbbf24"
                        stroke="#0f1012"
                        strokeWidth="1.5"
                        filter="url(#rl-gizmo-shadow)"
                      />
                    );
                  })()}
                </g>
              );
            }

            // 2. Vertical Offside Line: ONLY centered 10x28px drag capsule + top/bottom ticks inside videoContentRect
            if (obj.object_type === "offside_line") {
              const box = getObjectBoxPx(obj);
              const lx = box.cx;
              const yTop = videoContentRect.y + 8;
              const yBot = videoContentRect.y + videoContentRect.height - 8;
              const yMid = (yTop + yBot) * 0.5;
              return (
                <g key={obj.id} filter="url(#rl-gizmo-shadow)" className="cursor-ew-resize">
                  <line
                    x1={lx - 6}
                    y1={yTop}
                    x2={lx + 6}
                    y2={yTop}
                    stroke="#ffffff"
                    strokeWidth="2"
                    strokeLinecap="round"
                  />
                  <line
                    x1={lx - 6}
                    y1={yBot}
                    x2={lx + 6}
                    y2={yBot}
                    stroke="#ffffff"
                    strokeWidth="2"
                    strokeLinecap="round"
                  />
                  <rect
                    x={lx - 5}
                    y={yMid - 14}
                    width="10"
                    height="28"
                    rx="5"
                    fill="#ffffff"
                    stroke="#5b4ce6"
                    strokeWidth="2"
                  />
                  <line
                    x1={lx}
                    y1={yMid - 6}
                    x2={lx}
                    y2={yMid + 6}
                    stroke="#5b4ce6"
                    strokeWidth="1.5"
                    strokeLinecap="round"
                  />
                </g>
              );
            }

            // 3. Area / Shape Tools: sleek 8-handle bounding box + adaptive top/bottom rotation stalk (+ polygon vertices)
            const box = getObjectBoxPx(obj);
            const flipRotBottom = box.y < 36;
            const stalkStartY = flipRotBottom ? box.y + box.h : box.y;
            const stalkEndY = flipRotBottom ? box.y + box.h + 18 : box.y - 18;
            const rotCy = flipRotBottom ? box.y + box.h + 24 : box.y - 24;
            const rotTransform =
              Math.abs(box.rotDeg) > 0.01
                ? `rotate(${box.rotDeg.toFixed(2)} ${box.cx.toFixed(1)} ${box.cy.toFixed(1)})`
                : undefined;

            return (
              <g key={obj.id}>
                <g transform={rotTransform} filter="url(#rl-gizmo-shadow)">
                  {/* Crisp 1.5px solid Indigo/White bounding frame */}
                  <rect
                    x={box.x}
                    y={box.y}
                    width={box.w}
                    height={box.h}
                    fill="none"
                    stroke="#ffffff"
                    strokeWidth="2.5"
                    strokeOpacity="0.6"
                  />
                  <rect
                    x={box.x}
                    y={box.y}
                    width={box.w}
                    height={box.h}
                    fill="none"
                    stroke="#5b4ce6"
                    strokeWidth="1.5"
                  />

                  {/* Adaptive Rotation Handle (top stalk, flipping to bottom stalk if box.y < 36px) */}
                  <line
                    x1={box.cx}
                    y1={stalkStartY}
                    x2={box.cx}
                    y2={stalkEndY}
                    stroke="#5b4ce6"
                    strokeWidth="1.5"
                  />
                  <circle
                    cx={box.cx}
                    cy={rotCy}
                    r="6.5"
                    fill="#ffffff"
                    stroke="#5b4ce6"
                    strokeWidth="1.5"
                  />
                  <path
                    d={`M ${box.cx - 2.6} ${rotCy - 0.5} A 2.8 2.8 0 1 1 ${box.cx + 2.4} ${rotCy + 1.2}`}
                    fill="none"
                    stroke="#5b4ce6"
                    strokeWidth="1.3"
                    strokeLinecap="round"
                  />

                  {/* 4 Rounded Corner Resize Squares (8x8 px) */}
                  {[
                    [box.x, box.y],
                    [box.x + box.w, box.y],
                    [box.x + box.w, box.y + box.h],
                    [box.x, box.y + box.h],
                  ].map(([hx, hy], idx) => (
                    <rect
                      key={`c_${idx}`}
                      x={hx - 4}
                      y={hy - 4}
                      width="8"
                      height="8"
                      rx="2"
                      fill="#ffffff"
                      stroke="#5b4ce6"
                      strokeWidth="1.5"
                    />
                  ))}

                  {/* 4 Slim Pill Edge Handles */}
                  <rect
                    x={box.cx - 6}
                    y={box.y - 2.25}
                    width="12"
                    height="4.5"
                    rx="2"
                    fill="#ffffff"
                    stroke="#5b4ce6"
                    strokeWidth="1.4"
                  />
                  <rect
                    x={box.cx - 6}
                    y={box.y + box.h - 2.25}
                    width="12"
                    height="4.5"
                    rx="2"
                    fill="#ffffff"
                    stroke="#5b4ce6"
                    strokeWidth="1.4"
                  />
                  <rect
                    x={box.x - 2.25}
                    y={box.cy - 6}
                    width="4.5"
                    height="12"
                    rx="2"
                    fill="#ffffff"
                    stroke="#5b4ce6"
                    strokeWidth="1.4"
                  />
                  <rect
                    x={box.x + box.w - 2.25}
                    y={box.cy - 6}
                    width="4.5"
                    height="12"
                    rx="2"
                    fill="#ffffff"
                    stroke="#5b4ce6"
                    strokeWidth="1.4"
                  />
                </g>

                {/* Direct Vertex Handles on ZonePolygon corners */}
                {obj.object_type === "zone_polygon" &&
                  obj.handles.map((h, idx) => {
                    const hp = toStagePx(h);
                    return (
                      <circle
                        key={`v_${idx}`}
                        cx={hp.x}
                        cy={hp.y}
                        r="5"
                        fill="#ffffff"
                        stroke="#5b4ce6"
                        strokeWidth="2"
                        filter="url(#rl-gizmo-shadow)"
                      />
                    );
                  })}
              </g>
            );
          })}

          {/* 4-Point Manual Calibration Markers */}
          {calibratingManual &&
            manualPoints.map((p, idx) => {
              const sp = toStagePx(p);
              return (
                <circle
                  key={`calib_${idx}`}
                  cx={sp.x}
                  cy={sp.y}
                  r="7"
                  fill="#34d399"
                  stroke="#0f1012"
                  strokeWidth="2"
                />
              );
            })}

          {/* Marquee Selection Box */}
          {marquee && (() => {
            const p0 = toStagePx({ x: marquee.x, y: marquee.y });
            return (
              <rect
                x={p0.x}
                y={p0.y}
                width={marquee.w * videoContentRect.width}
                height={marquee.h * videoContentRect.height}
                fill="rgba(91, 76, 230, 0.16)"
                stroke="#5b4ce6"
                strokeWidth="1.5"
                strokeDasharray="5 3"
              />
            );
          })()}

          {/* Live Ghost Previews while Dragging */}
          {dragStart && dragCur && activeTool !== "select" && (() => {
            const sPx = toStagePx(dragStart);
            const cPx = toStagePx(dragCur);
            return (
              <>
                {(activeTool === "arrow_path" ||
                  activeTool === "ruler_measure" ||
                  activeTool === "magnifier") && (
                  <line
                    x1={sPx.x}
                    y1={sPx.y}
                    x2={cPx.x}
                    y2={cPx.y}
                    stroke="#f8b4cb"
                    strokeWidth="2"
                    strokeDasharray="6 4"
                  />
                )}
                {(activeTool === "player_ring" ||
                  activeTool === "spotlight" ||
                  activeTool === "magnifier") && (
                  <circle
                    cx={cPx.x}
                    cy={cPx.y}
                    r={activeTool === "magnifier" ? 42 : 26}
                    fill="rgba(248, 180, 203, 0.12)"
                    stroke="#f8b4cb"
                    strokeWidth="2"
                    strokeDasharray="5 4"
                  />
                )}
                {activeTool === "offside_line" && (
                  <line
                    x1={cPx.x}
                    y1={videoContentRect.y}
                    x2={cPx.x}
                    y2={videoContentRect.y + videoContentRect.height}
                    stroke="#f87171"
                    strokeWidth="2"
                    strokeDasharray="8 4"
                  />
                )}
              </>
            );
          })()}

          {/* Multi-Click ZonePolygon / ConnectedLine Rubber-Band Ghost */}
          {polyPoints.length > 0 && (
            <polyline
              points={[...polyPoints, ...(dragCur ? [dragCur] : [])]
                .map((p) => {
                  const sp = toStagePx(p);
                  return `${sp.x.toFixed(1)},${sp.y.toFixed(1)}`;
                })
                .join(" ")}
              fill={
                activeTool === "zone_polygon"
                  ? "rgba(91, 76, 230, 0.16)"
                  : "none"
              }
              stroke="#f8b4cb"
              strokeWidth="2"
              strokeDasharray="6 4"
            />
          )}
        </svg>
      )}

      {/* Live Rotation Angle Readout Pill */}
      {liveRotPill && (
        <div
          className="pointer-events-none absolute z-40 -translate-x-1/2 rounded-md border border-(--rl-accent) bg-(--rl-bg-surface)/95 px-2 py-0.5 font-mono text-[11px] font-bold text-(--rl-text-primary) shadow-lg tabular-nums"
          style={{
            left: `${Math.round(liveRotPill.x)}px`,
            top: `${Math.round(Math.max(8, liveRotPill.y))}px`,
          }}
        >
          {liveRotPill.deg.toFixed(1)} deg
        </div>
      )}

      {/* Floating Inline Canvas Text Editor (Enter confirms, Shift+Enter newline, Esc cancels) */}
      {inlineText && inlineStagePos && (
        <div
          className="pointer-events-auto absolute z-40"
          style={{
            left: `${Math.round(inlineStagePos.x)}px`,
            top: `${Math.round(inlineStagePos.y)}px`,
            transform: "translate(-50%, -50%)",
          }}
          onPointerDown={(e) => e.stopPropagation()}
        >
          <textarea
            ref={inlineInputRef}
            rows={1}
            value={inlineText.value}
            onChange={(e) => {
              const val = e.target.value;
              setInlineText((prev) => (prev ? { ...prev, value: val } : null));
            }}
            onKeyDown={(e) => {
              e.stopPropagation();
              if (e.key === "Enter" && !e.shiftKey) {
                e.preventDefault();
                commitInlineText();
              } else if (e.key === "Escape") {
                e.preventDefault();
                cancelInlineText();
              }
            }}
            onBlur={commitInlineText}
            placeholder={t("telestration.callout_placeholder")}
            aria-label={t("telestration.callout_placeholder")}
            className="rl-glass min-w-44 resize-none rounded-lg px-3 py-1.5 text-center text-sm font-bold text-(--rl-text-primary) outline-none ring-2 ring-(--rl-accent)"
          />
        </div>
      )}

      {/* Top Interactive Instruction Pill (4-Point Calibration, Re-Anchor, or Polygon) */}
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
