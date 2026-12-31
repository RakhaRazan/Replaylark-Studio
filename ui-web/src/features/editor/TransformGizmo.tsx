import { memo, useCallback, useEffect, useMemo, useRef } from "react";
import {
  createCoalescedInvoker,
  rpcBridge,
  type TimelineSequencePayload,
  type Transform2DParamsItem,
  type TransformCornersPayload,
} from "../../bridge/rpc";

type HandleId =
  | "tl"
  | "tr"
  | "br"
  | "bl"
  | "cropL"
  | "cropT"
  | "cropR"
  | "cropB"
  | "rotate"
  | "move";

export interface TransformGizmoProps {
  active: boolean;
  stripId: string | null;
  autoKeyframe: boolean;
  playheadMsRef: React.MutableRefObject<number>;
  onSequenceChange?: (seq: TimelineSequencePayload) => void;
}

const DEFAULT_PARAMS: Transform2DParamsItem = {
  posX: 0,
  posY: 0,
  scaleX: 1,
  scaleY: 1,
  keepAspectRatio: true,
  rotationDeg: 0,
  pivotX: 0.5,
  pivotY: 0.5,
  cropL: 0,
  cropT: 0,
  cropR: 0,
  cropB: 0,
  opacity: 1,
  aspectMode: 0,
};

function calcAspectFitScale(
  inW: number,
  inH: number,
  outW: number,
  outH: number,
  mode: number
): [number, number] {
  const sx = outW / Math.max(1, inW);
  const sy = outH / Math.max(1, inH);
  if (mode === 1) {
    const s = Math.max(sx, sy);
    return [s, s];
  }
  if (mode === 2) return [1, 1];
  if (mode === 3) return [sx, sy];
  const s = Math.min(sx, sy);
  return [s, s];
}

function calcCornersLocal(
  p: Transform2DParamsItem,
  w: number,
  h: number
): {
  corners: Array<[number, number]>;
  crops: Array<[number, number]>;
  center: [number, number];
  rotBase: [number, number];
  rotHandle: [number, number];
} {
  const [ax, ay] = calcAspectFitScale(w, h, w, h, p.aspectMode);
  const fsx = Math.max(1e-4, ax * p.scaleX);
  const fsy = Math.max(1e-4, ay * (p.keepAspectRatio ? p.scaleX : p.scaleY));
  const posOffX = ((w * fsx + w) * p.posX) * 0.5;
  const posOffY = ((h * fsy + h) * p.posY) * 0.5;
  const pivInX = p.pivotX * w;
  const pivInY = p.pivotY * h;
  const outOrgX = w * 0.5 + posOffX + (p.pivotX - 0.5) * w * fsx;
  const outOrgY = h * 0.5 + posOffY + (p.pivotY - 0.5) * h * fsy;
  const rad = (p.rotationDeg * Math.PI) / 180;
  const cos = Math.cos(rad);
  const sin = Math.sin(rad);

  const xform = (ix: number, iy: number): [number, number] => {
    const px = (ix - pivInX) * fsx;
    const py = (iy - pivInY) * fsy;
    return [cos * px - sin * py + outOrgX, sin * px + cos * py + outOrgY];
  };

  const x0 = p.cropL * w;
  const x1 = (1 - p.cropR) * w;
  const y0 = p.cropT * h;
  const y1 = (1 - p.cropB) * h;

  const tl = xform(x0, y0);
  const tr = xform(x1, y0);
  const br = xform(x1, y1);
  const bl = xform(x0, y1);

  const cropL: [number, number] = [(tl[0] + bl[0]) * 0.5, (tl[1] + bl[1]) * 0.5];
  const cropT: [number, number] = [(tl[0] + tr[0]) * 0.5, (tl[1] + tr[1]) * 0.5];
  const cropR: [number, number] = [(tr[0] + br[0]) * 0.5, (tr[1] + br[1]) * 0.5];
  const cropB: [number, number] = [(bl[0] + br[0]) * 0.5, (bl[1] + br[1]) * 0.5];

  const center: [number, number] = [
    (tl[0] + tr[0] + br[0] + bl[0]) * 0.25,
    (tl[1] + tr[1] + br[1] + bl[1]) * 0.25,
  ];

  let ux = tl[0] - bl[0];
  let uy = tl[1] - bl[1];
  const ulen = Math.hypot(ux, uy) || 1;
  ux /= ulen;
  uy /= ulen;
  const stalk = Math.max(24, h * 0.042);
  const rotHandle: [number, number] = [
    cropT[0] + ux * stalk,
    cropT[1] + uy * stalk,
  ];

  return {
    corners: [tl, tr, br, bl],
    crops: [cropL, cropT, cropR, cropB],
    center,
    rotBase: cropT,
    rotHandle,
  };
}

// 60 Hz hygiene: zero React re-renders during pointer drag!
// All SVG geometry and floating readout pill updates are applied imperatively via DOM refs.
export const TransformGizmo = memo(function TransformGizmo({
  active,
  stripId,
  autoKeyframe,
  playheadMsRef,
  onSequenceChange,
}: TransformGizmoProps) {
  const wrapRef = useRef<HTMLDivElement | null>(null);
  const polyRef = useRef<SVGPolygonElement | null>(null);
  const stalkRef = useRef<SVGLineElement | null>(null);
  const rotCircleRef = useRef<SVGCircleElement | null>(null);
  const cornerRefs = useRef<Array<SVGRectElement | null>>([null, null, null, null]);
  const cropRefs = useRef<Array<SVGRectElement | null>>([null, null, null, null]);
  const crossHRef = useRef<SVGLineElement | null>(null);
  const crossVRef = useRef<SVGLineElement | null>(null);
  const readoutRef = useRef<HTMLDivElement | null>(null);

  const paramsRef = useRef<Transform2DParamsItem>({ ...DEFAULT_PARAMS });
  const videoSizeRef = useRef<{ w: number; h: number }>({ w: 1280, h: 720 });
  const resolvedStripIdRef = useRef<string>(stripId ?? "");
  const dragRef = useRef<{
    handle: HandleId;
    startParams: Transform2DParamsItem;
    startPx: [number, number];
  } | null>(null);

  const onSequenceChangeRef = useRef(onSequenceChange);
  onSequenceChangeRef.current = onSequenceChange;

  // Latest-wins in-flight RPC coalescer for transform.setParams (max 1 in-flight call)
  const coalescedSetParams = useMemo(
    () =>
      createCoalescedInvoker(
        (
          targetStripId: string | undefined,
          timeMs: number,
          p: Transform2DParamsItem,
          autoKf: boolean,
          commit: boolean
        ) =>
          rpcBridge
            .invoke<TransformCornersPayload>("transform.setParams", {
              stripId: targetStripId,
              timeMs,
              patch: p,
              autoKeyframe: autoKf,
              commit,
            })
            .then((res) => {
              if (commit && res.sequence) {
                onSequenceChangeRef.current?.(res.sequence);
              }
            })
      ),
    []
  );

  useEffect(() => () => coalescedSetParams.cancel(), [coalescedSetParams]);

  const paintSvgImperative = useCallback(
    (p: Transform2DParamsItem, showSnapCrosshair: boolean, cursorClient?: [number, number]) => {
      const { w, h } = videoSizeRef.current;
      const g = calcCornersLocal(p, w, h);
      const toSvg = (pt: [number, number]): [number, number] => [
        (pt[0] / Math.max(1, w)) * 1000,
        (pt[1] / Math.max(1, h)) * 1000,
      ];

      const sc = g.corners.map(toSvg);
      const sh = g.crops.map(toSvg);
      const rb = toSvg(g.rotBase);
      const rh = toSvg(g.rotHandle);

      if (polyRef.current) {
        polyRef.current.setAttribute(
          "points",
          sc.map((c) => `${c[0].toFixed(2)},${c[1].toFixed(2)}`).join(" ")
        );
      }
      for (let i = 0; i < 4; ++i) {
        const el = cornerRefs.current[i];
        if (el) {
          el.setAttribute("x", (sc[i][0] - 6).toFixed(2));
          el.setAttribute("y", (sc[i][1] - 6).toFixed(2));
        }
        const cel = cropRefs.current[i];
        if (cel) {
          cel.setAttribute("x", (sh[i][0] - 5).toFixed(2));
          cel.setAttribute("y", (sh[i][1] - 5).toFixed(2));
          cel.setAttribute(
            "transform",
            `rotate(${(p.rotationDeg + 45).toFixed(1)} ${sh[i][0].toFixed(2)} ${sh[i][1].toFixed(2)})`
          );
        }
      }
      if (stalkRef.current) {
        stalkRef.current.setAttribute("x1", rb[0].toFixed(2));
        stalkRef.current.setAttribute("y1", rb[1].toFixed(2));
        stalkRef.current.setAttribute("x2", rh[0].toFixed(2));
        stalkRef.current.setAttribute("y2", rh[1].toFixed(2));
      }
      if (rotCircleRef.current) {
        rotCircleRef.current.setAttribute("cx", rh[0].toFixed(2));
        rotCircleRef.current.setAttribute("cy", rh[1].toFixed(2));
      }
      const snapX = showSnapCrosshair && Math.abs(g.center[0] - w * 0.5) < 10;
      const snapY = showSnapCrosshair && Math.abs(g.center[1] - h * 0.5) < 10;
      if (crossVRef.current) {
        crossVRef.current.style.opacity = snapX ? "0.75" : "0";
      }
      if (crossHRef.current) {
        crossHRef.current.style.opacity = snapY ? "0.75" : "0";
      }

      if (readoutRef.current) {
        if (cursorClient && wrapRef.current) {
          const rect = wrapRef.current.getBoundingClientRect();
          const lx = Math.max(8, Math.min(rect.width - 190, cursorClient[0] - rect.left + 14));
          const ly = Math.max(8, Math.min(rect.height - 34, cursorClient[1] - rect.top - 28));
          const [ax, ay] = calcAspectFitScale(w, h, w, h, p.aspectMode);
          const fsx = ax * p.scaleX;
          const fsy = ay * (p.keepAspectRatio ? p.scaleX : p.scaleY);
          const posPxX = Math.round(((w * fsx + w) * p.posX) * 0.5);
          const posPxY = Math.round(((h * fsy + h) * p.posY) * 0.5);
          const cropPct = Math.round((p.cropL + p.cropR + p.cropT + p.cropB) * 25);
          readoutRef.current.style.display = "block";
          readoutRef.current.style.transform = `translate3d(${lx.toFixed(0)}px, ${ly.toFixed(0)}px, 0)`;
          readoutRef.current.textContent =
            `Pos ${posPxX},${posPxY} | ${Math.round(p.scaleX * 100)}% | ${p.rotationDeg.toFixed(1)}deg | Crop ${cropPct}%`;
        } else {
          readoutRef.current.style.display = "none";
        }
      }
    },
    []
  );

  const syncFromBackend = useCallback(async () => {
    if (!active) return;
    try {
      const res = await rpcBridge.invoke<TransformCornersPayload>(
        "transform.getCorners",
        {
          stripId: stripId ?? undefined,
          timeMs: playheadMsRef.current,
        }
      );
      if (res && res.params) {
        paramsRef.current = { ...res.params };
        videoSizeRef.current = {
          w: res.videoWidth || 1280,
          h: res.videoHeight || 720,
        };
        resolvedStripIdRef.current = res.stripId || stripId || "";
        paintSvgImperative(paramsRef.current, false);
      }
    } catch {
      // Ignore
    }
  }, [active, paintSvgImperative, playheadMsRef, stripId]);

  useEffect(() => {
    if (!active) return;
    void syncFromBackend();
    const unsub = rpcBridge.subscribeTelemetry("timeline.changed", () => {
      if (!dragRef.current) {
        void syncFromBackend();
      }
    });
    return () => unsub();
  }, [active, syncFromBackend]);

  if (!active) return null;

  const clientToVideoPx = (clientX: number, clientY: number): [number, number] => {
    const el = wrapRef.current;
    const { w, h } = videoSizeRef.current;
    if (!el) return [w * 0.5, h * 0.5];
    const r = el.getBoundingClientRect();
    return [
      ((clientX - r.left) / Math.max(1, r.width)) * w,
      ((clientY - r.top) / Math.max(1, r.height)) * h,
    ];
  };

  const pushParams = (p: Transform2DParamsItem, commit: boolean) => {
    const targetId = resolvedStripIdRef.current || stripId || undefined;
    const tMs = playheadMsRef.current;
    if (commit) {
      void coalescedSetParams.flush(targetId, tMs, p, autoKeyframe, true);
    } else {
      coalescedSetParams.call(targetId, tMs, p, autoKeyframe, false);
    }
  };

  const beginDrag = (handle: HandleId, e: React.PointerEvent) => {
    e.stopPropagation();
    e.preventDefault();
    wrapRef.current?.setPointerCapture(e.pointerId);
    const pt = clientToVideoPx(e.clientX, e.clientY);
    dragRef.current = {
      handle,
      startParams: { ...paramsRef.current },
      startPx: pt,
    };
    paintSvgImperative(paramsRef.current, true, [e.clientX, e.clientY]);
  };

  const handlePointerMove = (e: React.PointerEvent<HTMLDivElement>) => {
    const d = dragRef.current;
    if (!d) return;
    e.stopPropagation();
    const cur = clientToVideoPx(e.clientX, e.clientY);
    const { w, h } = videoSizeRef.current;
    const sp = d.startParams;
    const next: Transform2DParamsItem = { ...sp };

    const [ax, ay] = calcAspectFitScale(w, h, w, h, sp.aspectMode);
    const fsx = Math.max(1e-4, ax * sp.scaleX);
    const fsy = Math.max(1e-4, ay * (sp.keepAspectRatio ? sp.scaleX : sp.scaleY));
    const rad = (sp.rotationDeg * Math.PI) / 180;
    const ux = Math.cos(rad);
    const uy = Math.sin(rad);
    const vx = -Math.sin(rad);
    const vy = Math.cos(rad);
    const dx = cur[0] - d.startPx[0];
    const dy = cur[1] - d.startPx[1];

    if (d.handle === "move") {
      const denomX = Math.max(1, (w * fsx + w) * 0.5);
      const denomY = Math.max(1, (h * fsy + h) * 0.5);
      next.posX = Math.max(-1.5, Math.min(1.5, sp.posX + dx / denomX));
      next.posY = Math.max(-1.5, Math.min(1.5, sp.posY + dy / denomY));
      const g = calcCornersLocal(next, w, h);
      if (Math.abs(g.center[0] - w * 0.5) < 8) {
        next.posX += (w * 0.5 - g.center[0]) / denomX;
      }
      if (Math.abs(g.center[1] - h * 0.5) < 8) {
        next.posY += (h * 0.5 - g.center[1]) / denomY;
      }
    } else if (d.handle === "rotate") {
      const g0 = calcCornersLocal(sp, w, h);
      const a0 = Math.atan2(d.startPx[1] - g0.center[1], d.startPx[0] - g0.center[0]);
      const a1 = Math.atan2(cur[1] - g0.center[1], cur[0] - g0.center[0]);
      let rot = sp.rotationDeg + ((a1 - a0) * 180) / Math.PI;
      if (e.shiftKey) rot = Math.round(rot / 15) * 15;
      while (rot > 180) rot -= 360;
      while (rot < -180) rot += 360;
      next.rotationDeg = rot;
      const g1 = calcCornersLocal(next, w, h);
      const denomX = Math.max(1, (w * fsx + w) * 0.5);
      const denomY = Math.max(1, (h * fsy + h) * 0.5);
      next.posX += (g0.center[0] - g1.center[0]) / denomX;
      next.posY += (g0.center[1] - g1.center[1]) / denomY;
    } else if (
      d.handle === "cropL" ||
      d.handle === "cropR" ||
      d.handle === "cropT" ||
      d.handle === "cropB"
    ) {
      if (d.handle === "cropL") {
        next.cropL = Math.max(0, Math.min(0.95 - sp.cropR, sp.cropL + (dx * ux + dy * uy) / (w * fsx)));
      } else if (d.handle === "cropR") {
        next.cropR = Math.max(0, Math.min(0.95 - sp.cropL, sp.cropR - (dx * ux + dy * uy) / (w * fsx)));
      } else if (d.handle === "cropT") {
        next.cropT = Math.max(0, Math.min(0.95 - sp.cropB, sp.cropT + (dx * vx + dy * vy) / (h * fsy)));
      } else {
        next.cropB = Math.max(0, Math.min(0.95 - sp.cropT, sp.cropB - (dx * vx + dy * vy) / (h * fsy)));
      }
    } else {
      // Corner scale with exact opposite-corner re-pinning
      const dragIdx =
        d.handle === "tl" ? 0 : d.handle === "tr" ? 1 : d.handle === "br" ? 2 : 3;
      const oppIdx = (dragIdx + 2) % 4;
      const g0 = calcCornersLocal(sp, w, h);
      const anchor = g0.corners[oppIdx];
      const newHandle: [number, number] = [
        g0.corners[dragIdx][0] + dx,
        g0.corners[dragIdx][1] + dy,
      ];
      const rx = newHandle[0] - anchor[0];
      const ry = newHandle[1] - anchor[1];
      const projX = rx * ux + ry * uy;
      const projY = rx * vx + ry * vy;
      const newW = Math.max(8, dragIdx === 1 || dragIdx === 2 ? projX : -projX);
      const newH = Math.max(8, dragIdx === 2 || dragIdx === 3 ? projY : -projY);
      const cropInW = Math.max(1, (1 - sp.cropL - sp.cropR) * w);
      const cropInH = Math.max(1, (1 - sp.cropT - sp.cropB) * h);
      const sx = Math.max(0.05, Math.min(8, newW / Math.max(1e-4, cropInW * ax)));
      const sy = Math.max(0.05, Math.min(8, newH / Math.max(1e-4, cropInH * ay)));
      if (sp.keepAspectRatio || e.shiftKey) {
        const u = Math.max(0.05, Math.min(8, 0.5 * (sx + sy)));
        next.scaleX = u;
        next.scaleY = u;
      } else {
        next.scaleX = sx;
        next.scaleY = sy;
      }
      const g1 = calcCornersLocal(next, w, h);
      const nextFsx = Math.max(1e-4, ax * next.scaleX);
      const nextFsy = Math.max(1e-4, ay * (next.keepAspectRatio ? next.scaleX : next.scaleY));
      const denomX = Math.max(1, (w * nextFsx + w) * 0.5);
      const denomY = Math.max(1, (h * nextFsy + h) * 0.5);
      next.posX += (anchor[0] - g1.corners[oppIdx][0]) / denomX;
      next.posY += (anchor[1] - g1.corners[oppIdx][1]) / denomY;
    }

    paramsRef.current = next;
    paintSvgImperative(next, true, [e.clientX, e.clientY]);
    pushParams(next, false);
  };

  const handlePointerUp = (e: React.PointerEvent<HTMLDivElement>) => {
    if (!dragRef.current) return;
    e.stopPropagation();
    try {
      wrapRef.current?.releasePointerCapture(e.pointerId);
    } catch {
      // Ignore
    }
    dragRef.current = null;
    paintSvgImperative(paramsRef.current, false);
    pushParams(paramsRef.current, true);
  };

  return (
    <div
      ref={wrapRef}
      onPointerMove={handlePointerMove}
      onPointerUp={handlePointerUp}
      className="pointer-events-auto absolute inset-0 z-20 select-none"
    >
      <svg
        className="h-full w-full overflow-visible"
        viewBox="0 0 1000 1000"
        preserveAspectRatio="none"
      >
        {/* Subtle Center Alignment Crosshair (visible ONLY while actively dragging near center) */}
        <line
          ref={crossVRef}
          x1="500"
          y1="0"
          x2="500"
          y2="1000"
          stroke="#f8b4cb"
          strokeWidth="1"
          strokeDasharray="6 4"
          vectorEffect="non-scaling-stroke"
          style={{ opacity: 0, pointerEvents: "none" }}
        />
        <line
          ref={crossHRef}
          x1="0"
          y1="500"
          x2="1000"
          y2="500"
          stroke="#f8b4cb"
          strokeWidth="1"
          strokeDasharray="6 4"
          vectorEffect="non-scaling-stroke"
          style={{ opacity: 0, pointerEvents: "none" }}
        />

        {/* Interior Move Polygon + Accent Bounding Box */}
        <polygon
          ref={polyRef}
          points="0,0 1000,0 1000,1000 0,1000"
          fill="rgba(91, 76, 230, 0.04)"
          stroke="#5b4ce6"
          strokeWidth="2"
          vectorEffect="non-scaling-stroke"
          className="cursor-move"
          onPointerDown={(e) => beginDrag("move", e)}
        />

        {/* Top-Stalk Rotation Tether + Handle */}
        <line
          ref={stalkRef}
          x1="500"
          y1="0"
          x2="500"
          y2="-40"
          stroke="#f8b4cb"
          strokeWidth="1.5"
          vectorEffect="non-scaling-stroke"
        />
        <circle
          ref={rotCircleRef}
          cx="500"
          cy="-40"
          r="7"
          fill="#ffffff"
          stroke="#f8b4cb"
          strokeWidth="2"
          vectorEffect="non-scaling-stroke"
          className="cursor-grab active:cursor-grabbing"
          onPointerDown={(e) => beginDrag("rotate", e)}
        />

        {/* 4 Rotated Edge-Midpoint Crop Diamonds */}
        {(["cropL", "cropT", "cropR", "cropB"] as const).map((cid, idx) => (
          <rect
            key={cid}
            ref={(el) => {
              cropRefs.current[idx] = el;
            }}
            x="0"
            y="0"
            width="10"
            height="10"
            fill="#fbbf24"
            stroke="#0f1012"
            strokeWidth="1.5"
            vectorEffect="non-scaling-stroke"
            className={
              idx === 0 || idx === 2 ? "cursor-ew-resize" : "cursor-ns-resize"
            }
            onPointerDown={(e) => beginDrag(cid, e)}
          />
        ))}

        {/* 4 Corner Scale Squares */}
        {(["tl", "tr", "br", "bl"] as const).map((cid, idx) => (
          <rect
            key={cid}
            ref={(el) => {
              cornerRefs.current[idx] = el;
            }}
            x="0"
            y="0"
            width="12"
            height="12"
            rx="1.5"
            fill="#ffffff"
            stroke="#5b4ce6"
            strokeWidth="2"
            vectorEffect="non-scaling-stroke"
            className={
              idx === 0 || idx === 2
                ? "cursor-nwse-resize"
                : "cursor-nesw-resize"
            }
            onPointerDown={(e) => beginDrag(cid, e)}
          />
        ))}
      </svg>

      {/* Imperative Live Floating Numeric Readout Pill (0 React re-renders during drag) */}
      <div
        ref={readoutRef}
        className="rl-glass pointer-events-none absolute top-0 left-0 z-30 hidden rounded-md px-2 py-0.5 font-mono text-[10px] font-semibold tabular-nums"
        style={{ color: "var(--rl-text-primary)" }}
      />
    </div>
  );
});
