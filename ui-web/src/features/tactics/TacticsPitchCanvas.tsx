import { useCallback, useEffect, useRef, useState } from "react";
import type {
  Board2dDocumentData,
  Board2dGraphic,
  Board2dGraphicKind,
  Board2dPoint,
  Board2dStep,
  Board2dToken,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { BoardSelection, BoardToolId } from "./types";

interface TacticsPitchCanvasProps {
  board: Board2dDocumentData;
  activeStepIndex: number;
  activeTool: BoardToolId;
  addPlayerTeam: "home" | "away";
  selection: BoardSelection;
  canUndo: boolean;
  canRedo: boolean;
  onSelect: (sel: BoardSelection) => void;
  onAddToken: (team: "home" | "away", x: number, y: number) => void;
  onMoveTokenCommit: (tokenId: string, x: number, y: number) => void;
  onMoveBallCommit: (x: number, y: number) => void;
  onAddGraphic: (
    kind: Board2dGraphicKind,
    pts: Board2dPoint[],
    text?: string
  ) => void;
  onUpdateGraphicCurveCommit: (
    graphicId: string,
    curveCtrl: Board2dPoint
  ) => void;
  onUndo: () => void;
  onRedo: () => void;
  onSelectStep: (idx: number) => void;
}

interface PitchTransform {
  padX: number;
  padY: number;
  drawW: number;
  drawH: number;
  lenM: number;
  widM: number;
  vertical: boolean;
  pxPerM: number;
}

function easeInOutCubic(t: number): number {
  const c = Math.max(0, Math.min(1, t));
  return c < 0.5 ? 4 * c * c * c : 1 - Math.pow(-2 * c + 2, 3) / 2;
}

function quadBezier(
  p0: Board2dPoint,
  ctrl: Board2dPoint,
  p1: Board2dPoint,
  t: number
): Board2dPoint {
  const inv = 1 - t;
  return {
    x: inv * inv * p0.x + 2 * inv * t * ctrl.x + t * t * p1.x,
    y: inv * inv * p0.y + 2 * inv * t * ctrl.y + t * t * p1.y,
  };
}

function computeTransform(
  w: number,
  h: number,
  board: Board2dDocumentData
): PitchTransform {
  const lenM = Math.max(10, board.pitchLengthM);
  const widM = Math.max(10, board.pitchWidthM);
  const vertical = board.orientation === "vertical";
  const aspect = vertical ? widM / lenM : lenM / widM;
  const margin = 28;
  const availW = Math.max(100, w - margin * 2);
  const availH = Math.max(100, h - margin * 2);
  let drawW = availW;
  let drawH = drawW / aspect;
  if (drawH > availH) {
    drawH = availH;
    drawW = drawH * aspect;
  }
  const padX = (w - drawW) * 0.5;
  const padY = (h - drawH) * 0.5;
  const pxPerM = vertical ? drawH / lenM : drawW / lenM;
  return { padX, padY, drawW, drawH, lenM, widM, vertical, pxPerM };
}

function pitchToScreen(pt: Board2dPoint, tr: PitchTransform): Board2dPoint {
  if (tr.vertical) {
    return {
      x: tr.padX + (pt.y / tr.widM) * tr.drawW,
      y: tr.padY + (1 - pt.x / tr.lenM) * tr.drawH,
    };
  }
  return {
    x: tr.padX + (pt.x / tr.lenM) * tr.drawW,
    y: tr.padY + (pt.y / tr.widM) * tr.drawH,
  };
}

function screenToPitch(pt: Board2dPoint, tr: PitchTransform): Board2dPoint {
  if (tr.vertical) {
    const y = ((pt.x - tr.padX) / tr.drawW) * tr.widM;
    const x = (1 - (pt.y - tr.padY) / tr.drawH) * tr.lenM;
    return {
      x: Math.max(0.5, Math.min(tr.lenM - 0.5, x)),
      y: Math.max(0.5, Math.min(tr.widM - 0.5, y)),
    };
  }
  const x = ((pt.x - tr.padX) / tr.drawW) * tr.lenM;
  const y = ((pt.y - tr.padY) / tr.drawH) * tr.widM;
  return {
    x: Math.max(0.5, Math.min(tr.lenM - 0.5, x)),
    y: Math.max(0.5, Math.min(tr.widM - 0.5, y)),
  };
}

function drawPitchMarkings(
  ctx: CanvasRenderingContext2D,
  board: Board2dDocumentData,
  tr: PitchTransform
) {
  const { padX, padY, drawW, drawH, lenM, widM, pxPerM } = tr;
  const toS = (x: number, y: number) => pitchToScreen({ x, y }, tr);

  // Outer surround
  ctx.fillStyle = "#163822";
  ctx.fillRect(padX - 14, padY - 14, drawW + 28, drawH + 28);

  // Alternating mowing stripes
  const stripes = board.pitchType === "half_pitch" ? 6 : 12;
  ctx.save();
  ctx.beginPath();
  ctx.rect(padX, padY, drawW, drawH);
  ctx.clip();
  for (let i = 0; i < stripes; i++) {
    ctx.fillStyle = i % 2 === 0 ? "#1f5e34" : "#246b3c";
    if (tr.vertical) {
      const sh = drawH / stripes;
      ctx.fillRect(padX, padY + i * sh, drawW, sh + 1);
    } else {
      const sw = drawW / stripes;
      ctx.fillRect(padX + i * sw, padY, sw + 1, drawH);
    }
  }
  ctx.restore();

  // Crisp white pitch lines
  ctx.strokeStyle = "rgba(255, 255, 255, 0.88)";
  ctx.lineWidth = Math.max(1.5, Math.min(2.4, pxPerM * 0.14));
  ctx.lineCap = "round";
  ctx.lineJoin = "round";

  // Touchline & goal lines
  ctx.strokeRect(padX, padY, drawW, drawH);

  const lineRect = (x0: number, y0: number, x1: number, y1: number) => {
    const a = toS(x0, y0);
    const b = toS(x1, y1);
    ctx.strokeRect(
      Math.min(a.x, b.x),
      Math.min(a.y, b.y),
      Math.abs(b.x - a.x),
      Math.abs(b.y - a.y)
    );
  };

  const spot = (x: number, y: number, r = 2.6) => {
    const p = toS(x, y);
    ctx.beginPath();
    ctx.arc(p.x, p.y, r, 0, Math.PI * 2);
    ctx.fillStyle = "rgba(255,255,255,0.92)";
    ctx.fill();
  };

  const isHalf = board.pitchType === "half_pitch";
  const isFutsal = board.pitchType === "futsal_40x20";
  const isMini = board.pitchType === "mini_60x40";

  const penDepth = isFutsal ? 6.0 : isMini ? 10.0 : 16.5;
  const penWidth = isFutsal ? 12.0 : isMini ? 24.0 : 40.32;
  const sixDepth = isFutsal ? 0 : isMini ? 4.0 : 5.5;
  const sixWidth = isFutsal ? 0 : isMini ? 11.0 : 18.32;
  const penSpotDist = isFutsal ? 6.0 : isMini ? 8.0 : 11.0;
  const centerR = isFutsal ? 3.0 : isMini ? 6.0 : 9.15;
  const goalWidth = isFutsal ? 3.0 : isMini ? 5.0 : 7.32;
  const goalDepth = isFutsal ? 1.2 : 2.0;

  if (!isHalf) {
    // Halfway line
    const midA = toS(lenM * 0.5, 0);
    const midB = toS(lenM * 0.5, widM);
    ctx.beginPath();
    ctx.moveTo(midA.x, midA.y);
    ctx.lineTo(midB.x, midB.y);
    ctx.stroke();

    // Center circle & spot
    const c = toS(lenM * 0.5, widM * 0.5);
    ctx.beginPath();
    ctx.arc(c.x, c.y, centerR * pxPerM, 0, Math.PI * 2);
    ctx.stroke();
    spot(lenM * 0.5, widM * 0.5, 3);

    // Left penalty area & goal
    lineRect(0, (widM - penWidth) * 0.5, penDepth, (widM + penWidth) * 0.5);
    if (sixDepth > 0) {
      lineRect(0, (widM - sixWidth) * 0.5, sixDepth, (widM + sixWidth) * 0.5);
    }
    spot(penSpotDist, widM * 0.5);
    lineRect(-goalDepth, (widM - goalWidth) * 0.5, 0, (widM + goalWidth) * 0.5);

    // Left penalty arc
    if (!isFutsal) {
      const lp = toS(penSpotDist, widM * 0.5);
      ctx.save();
      ctx.beginPath();
      const boxEdge = toS(penDepth, 0);
      if (tr.vertical) {
        ctx.rect(padX, padY, drawW, boxEdge.y - padY);
      } else {
        ctx.rect(boxEdge.x, padY, padX + drawW - boxEdge.x, drawH);
      }
      ctx.clip();
      ctx.beginPath();
      ctx.arc(lp.x, lp.y, centerR * pxPerM, 0, Math.PI * 2);
      ctx.stroke();
      ctx.restore();
    }
  } else {
    // Half-pitch: center semicircle on x = 0
    const c = toS(0, widM * 0.5);
    ctx.save();
    ctx.beginPath();
    ctx.rect(padX, padY, drawW, drawH);
    ctx.clip();
    ctx.beginPath();
    ctx.arc(c.x, c.y, centerR * pxPerM, 0, Math.PI * 2);
    ctx.stroke();
    ctx.restore();
    spot(0, widM * 0.5, 3);
  }

  // Right (attacking) penalty area & goal
  lineRect(
    lenM - penDepth,
    (widM - penWidth) * 0.5,
    lenM,
    (widM + penWidth) * 0.5
  );
  if (sixDepth > 0) {
    lineRect(
      lenM - sixDepth,
      (widM - sixWidth) * 0.5,
      lenM,
      (widM + sixWidth) * 0.5
    );
  }
  spot(lenM - penSpotDist, widM * 0.5);
  lineRect(
    lenM,
    (widM - goalWidth) * 0.5,
    lenM + goalDepth,
    (widM + goalWidth) * 0.5
  );

  if (!isFutsal) {
    const rp = toS(lenM - penSpotDist, widM * 0.5);
    ctx.save();
    ctx.beginPath();
    const boxEdge = toS(lenM - penDepth, 0);
    if (tr.vertical) {
      ctx.rect(padX, boxEdge.y, drawW, padY + drawH - boxEdge.y);
    } else {
      ctx.rect(padX, padY, boxEdge.x - padX, drawH);
    }
    ctx.clip();
    ctx.beginPath();
    ctx.arc(rp.x, rp.y, centerR * pxPerM, 0, Math.PI * 2);
    ctx.stroke();
    ctx.restore();
  }
}

function drawArrowhead(
  ctx: CanvasRenderingContext2D,
  from: Board2dPoint,
  to: Board2dPoint,
  color: string,
  size = 11
) {
  const angle = Math.atan2(to.y - from.y, to.x - from.x);
  ctx.fillStyle = color;
  ctx.beginPath();
  ctx.moveTo(to.x, to.y);
  ctx.lineTo(
    to.x - size * Math.cos(angle - Math.PI / 6),
    to.y - size * Math.sin(angle - Math.PI / 6)
  );
  ctx.lineTo(
    to.x - size * Math.cos(angle + Math.PI / 6),
    to.y - size * Math.sin(angle + Math.PI / 6)
  );
  ctx.closePath();
  ctx.fill();
}

function drawGraphicItem(
  ctx: CanvasRenderingContext2D,
  g: Board2dGraphic,
  tr: PitchTransform,
  selected: boolean,
  reveal = 1.0
) {
  if (g.pts.length === 0) return;
  const sPts = g.pts.map((p) => pitchToScreen(p, tr));
  ctx.save();

  if (g.kind === "zone" && sPts.length >= 3) {
    ctx.beginPath();
    ctx.moveTo(sPts[0].x, sPts[0].y);
    for (let i = 1; i < sPts.length; i++) {
      ctx.lineTo(sPts[i].x, sPts[i].y);
    }
    ctx.closePath();
    ctx.fillStyle = g.color;
    ctx.globalAlpha = Math.max(0.14, Math.min(0.45, g.opacity));
    ctx.fill();
    ctx.globalAlpha = 0.92;
    ctx.strokeStyle = g.color;
    ctx.lineWidth = selected ? 3 : 2;
    ctx.stroke();
  } else if (g.kind === "formation_line" && sPts.length >= 2) {
    ctx.beginPath();
    ctx.moveTo(sPts[0].x, sPts[0].y);
    for (let i = 1; i < sPts.length; i++) {
      ctx.lineTo(sPts[i].x, sPts[i].y);
    }
    ctx.strokeStyle = g.color;
    ctx.lineWidth = selected ? 3.5 : 2.5;
    if (g.dashed) ctx.setLineDash([8, 6]);
    ctx.stroke();
    ctx.setLineDash([]);
    for (const p of sPts) {
      ctx.beginPath();
      ctx.arc(p.x, p.y, 4, 0, Math.PI * 2);
      ctx.fillStyle = g.color;
      ctx.fill();
    }
  } else if (g.kind === "text_callout") {
    const p = sPts[0];
    const txt = g.text || "Note";
    ctx.font = "600 12px 'Segoe UI', system-ui, sans-serif";
    const metrics = ctx.measureText(txt);
    const padX = 8;
    const bw = metrics.width + padX * 2;
    const bh = 24;
    ctx.fillStyle = "rgba(15, 16, 18, 0.84)";
    ctx.strokeStyle = selected ? "#5B4CE6" : g.color;
    ctx.lineWidth = selected ? 2.2 : 1.5;
    ctx.beginPath();
    ctx.roundRect(p.x - bw * 0.5, p.y - bh * 0.5, bw, bh, 6);
    ctx.fill();
    ctx.stroke();
    ctx.fillStyle = "#F4F5F7";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.fillText(txt, p.x, p.y);
  } else if (sPts.length >= 2) {
    // pass_arrow or run_arrow
    const p0 = sPts[0];
    const p1 = sPts[sPts.length - 1];
    const ctrl = g.curveCtrl ? pitchToScreen(g.curveCtrl, tr) : null;
    const steps = 28;
    const maxStep = Math.max(2, Math.round(steps * Math.max(0.05, Math.min(1, reveal))));

    ctx.beginPath();
    ctx.moveTo(p0.x, p0.y);
    let prevPt = p0;
    let endPt = p1;
    for (let i = 1; i <= maxStep; i++) {
      const u = i / steps;
      const pt = ctrl
        ? quadBezier(p0, ctrl, p1, u)
        : { x: p0.x + (p1.x - p0.x) * u, y: p0.y + (p1.y - p0.y) * u };
      ctx.lineTo(pt.x, pt.y);
      if (i === maxStep - 1) prevPt = pt;
      if (i === maxStep) endPt = pt;
    }
    ctx.strokeStyle = g.color;
    ctx.lineWidth = selected ? 3.8 : 2.8;
    if (g.dashed || g.kind === "run_arrow") ctx.setLineDash([8, 6]);
    ctx.stroke();
    ctx.setLineDash([]);
    drawArrowhead(ctx, prevPt, endPt, g.color, selected ? 13 : 11);

    // 12px midpoint grab handle when selected
    if (selected) {
      const mid = ctrl
        ? quadBezier(p0, ctrl, p1, 0.5)
        : { x: (p0.x + p1.x) * 0.5, y: (p0.y + p1.y) * 0.5 };
      ctx.beginPath();
      ctx.arc(mid.x, mid.y, 7, 0, Math.PI * 2);
      ctx.fillStyle = "#5B4CE6";
      ctx.fill();
      ctx.lineWidth = 2;
      ctx.strokeStyle = "#FFFFFF";
      ctx.stroke();
    }
  }

  ctx.restore();
}

function drawToken(
  ctx: CanvasRenderingContext2D,
  tok: Board2dToken,
  tr: PitchTransform,
  selected: boolean
) {
  const p = pitchToScreen({ x: tok.x, y: tok.y }, tr);
  const r = Math.max(12, Math.min(18, tr.pxPerM * 1.45));

  ctx.save();
  // Soft drop shadow
  ctx.beginPath();
  ctx.arc(p.x, p.y + 2, r, 0, Math.PI * 2);
  ctx.fillStyle = "rgba(0, 0, 0, 0.35)";
  ctx.fill();

  // Token circle
  ctx.beginPath();
  ctx.arc(p.x, p.y, r, 0, Math.PI * 2);
  ctx.fillStyle = tok.color;
  ctx.fill();
  ctx.lineWidth = selected ? 3 : 2;
  ctx.strokeStyle = selected ? "#FFD166" : "#FFFFFF";
  ctx.stroke();

  // Jersey number
  ctx.fillStyle = tok.color.toLowerCase() === "#f4f5f7" ? "#14161B" : "#FFFFFF";
  ctx.font = `700 ${Math.round(r * 0.82)}px 'Segoe UI', system-ui, sans-serif`;
  ctx.textAlign = "center";
  ctx.textBaseline = "middle";
  ctx.fillText(tok.number, p.x, p.y + 0.5);

  // Role label below token
  if (tok.label) {
    ctx.font = "600 10px 'Segoe UI', system-ui, sans-serif";
    ctx.fillStyle = "rgba(255, 255, 255, 0.92)";
    ctx.fillText(tok.label, p.x, p.y + r + 10);
  }
  ctx.restore();
}

function drawBall(
  ctx: CanvasRenderingContext2D,
  x: number,
  y: number,
  tr: PitchTransform,
  selected: boolean
) {
  const p = pitchToScreen({ x, y }, tr);
  const r = Math.max(6.5, Math.min(9.5, tr.pxPerM * 0.72));
  ctx.save();
  ctx.beginPath();
  ctx.arc(p.x, p.y + 1.5, r, 0, Math.PI * 2);
  ctx.fillStyle = "rgba(0, 0, 0, 0.38)";
  ctx.fill();

  ctx.beginPath();
  ctx.arc(p.x, p.y, r, 0, Math.PI * 2);
  ctx.fillStyle = "#FFFFFF";
  ctx.fill();
  ctx.lineWidth = selected ? 2.5 : 1.5;
  ctx.strokeStyle = selected ? "#FFD166" : "#14161B";
  ctx.stroke();

  ctx.beginPath();
  ctx.arc(p.x, p.y, r * 0.38, 0, Math.PI * 2);
  ctx.fillStyle = "#14161B";
  ctx.fill();
  ctx.restore();
}

export function TacticsPitchCanvas({
  board,
  activeStepIndex,
  activeTool,
  addPlayerTeam,
  selection,
  canUndo,
  canRedo,
  onSelect,
  onAddToken,
  onMoveTokenCommit,
  onMoveBallCommit,
  onAddGraphic,
  onUpdateGraphicCurveCommit,
  onUndo,
  onRedo,
  onSelectStep,
}: TacticsPitchCanvasProps) {
  const { t } = useI18n();
  const wrapRef = useRef<HTMLDivElement | null>(null);
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const scrubberRef = useRef<HTMLInputElement | null>(null);
  const timeLabelRef = useRef<HTMLSpanElement | null>(null);

  // Playback UI buttons only re-render when toggled (NEVER per frame)
  const [isPlaying, setIsPlaying] = useState(false);
  const [loopEnabled, setLoopEnabled] = useState(true);
  const [speed, setSpeed] = useState<0.5 | 1 | 1.5>(1);

  // Inline text callout popover state
  const [textDraft, setTextDraft] = useState<{
    screenX: number;
    screenY: number;
    pitchPt: Board2dPoint;
    value: string;
  } | null>(null);

  // Imperative refs for zero-React-rerender 60fps playback & drag
  const boardRef = useRef(board);
  const stepIdxRef = useRef(activeStepIndex);
  const selectionRef = useRef(selection);
  const playbackRef = useRef({
    playing: false,
    loop: true,
    speed: 1,
    timeMs: 0,
    lastTs: 0,
  });

  const dragRef = useRef<{
    kind: "token" | "ball" | "arrow_draw" | "curve_handle";
    id?: string;
    startPitch: Board2dPoint;
    currPitch: Board2dPoint;
  } | null>(null);

  const polyPtsRef = useRef<Board2dPoint[]>([]);
  const hoverPitchRef = useRef<Board2dPoint | null>(null);
  const trRef = useRef<PitchTransform | null>(null);

  boardRef.current = board;
  stepIdxRef.current = activeStepIndex;
  selectionRef.current = selection;
  playbackRef.current.loop = loopEnabled;
  playbackRef.current.speed = speed;

  const evaluateAtTime = useCallback(
    (b: Board2dDocumentData, timeMs: number): {
      tokens: Board2dToken[];
      ball: { x: number; y: number };
      graphics: Board2dGraphic[];
      reveal: number;
      stepIdx: number;
    } => {
      const steps = b.steps;
      if (steps.length === 0) {
        return { tokens: [], ball: { x: b.pitchLengthM * 0.5, y: b.pitchWidthM * 0.5 }, graphics: [], reveal: 1, stepIdx: 0 };
      }
      let acc = 0;
      let idx = 0;
      for (let i = 0; i < steps.length; i++) {
        const dur = Math.max(500, steps[i].durationMs);
        if (timeMs < acc + dur || i === steps.length - 1) {
          idx = i;
          break;
        }
        acc += dur;
      }
      const curStep = steps[idx];
      const dur = Math.max(500, curStep.durationMs);
      const localT = Math.max(0, Math.min(1, (timeMs - acc) / dur));
      const u = easeInOutCubic(localT);
      const reveal = Math.min(1, localT / 0.55);

      if (idx + 1 >= steps.length) {
        return {
          tokens: curStep.tokens,
          ball: { x: curStep.ball.x, y: curStep.ball.y },
          graphics: curStep.graphics,
          reveal: 1,
          stepIdx: idx,
        };
      }

      const nextStep = steps[idx + 1];
      const nextById = new Map<string, Board2dToken>();
      for (const tok of nextStep.tokens) nextById.set(tok.id, tok);

      const interpTokens: Board2dToken[] = curStep.tokens.map((tok) => {
        const nxt = nextById.get(tok.id);
        if (!nxt) return tok;
        const pos = nxt.curveCtrl
          ? quadBezier({ x: tok.x, y: tok.y }, nxt.curveCtrl, { x: nxt.x, y: nxt.y }, u)
          : { x: tok.x + (nxt.x - tok.x) * u, y: tok.y + (nxt.y - tok.y) * u };
        return { ...tok, x: pos.x, y: pos.y };
      });

      const ballPos = nextStep.ball.curveCtrl
        ? quadBezier(curStep.ball, nextStep.ball.curveCtrl, nextStep.ball, u)
        : {
            x: curStep.ball.x + (nextStep.ball.x - curStep.ball.x) * u,
            y: curStep.ball.y + (nextStep.ball.y - curStep.ball.y) * u,
          };

      return {
        tokens: interpTokens,
        ball: ballPos,
        graphics: curStep.graphics,
        reveal,
        stepIdx: idx,
      };
    },
    []
  );

  const renderCanvas = useCallback(() => {
    const canvas = canvasRef.current;
    const wrap = wrapRef.current;
    if (!canvas || !wrap) return;

    const rect = wrap.getBoundingClientRect();
    const cssW = Math.max(200, Math.floor(rect.width));
    const cssH = Math.max(160, Math.floor(rect.height));
    const dpr = window.devicePixelRatio || 1;
    if (canvas.width !== Math.floor(cssW * dpr) || canvas.height !== Math.floor(cssH * dpr)) {
      canvas.width = Math.floor(cssW * dpr);
      canvas.height = Math.floor(cssH * dpr);
      canvas.style.width = `${cssW}px`;
      canvas.style.height = `${cssH}px`;
    }

    const ctx = canvas.getContext("2d");
    if (!ctx) return;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cssW, cssH);

    const b = boardRef.current;
    const tr = computeTransform(cssW, cssH, b);
    trRef.current = tr;

    drawPitchMarkings(ctx, b, tr);

    const pb = playbackRef.current;
    let tokens: Board2dToken[];
    let ballPos: { x: number; y: number };
    let graphics: Board2dGraphic[];
    let reveal = 1;

    if (pb.playing) {
      const ev = evaluateAtTime(b, pb.timeMs);
      tokens = ev.tokens;
      ballPos = ev.ball;
      graphics = ev.graphics;
      reveal = ev.reveal;
    } else {
      const step: Board2dStep | undefined = b.steps[stepIdxRef.current] ?? b.steps[0];
      tokens = step ? step.tokens : [];
      ballPos = step ? { x: step.ball.x, y: step.ball.y } : { x: b.pitchLengthM * 0.5, y: b.pitchWidthM * 0.5 };
      graphics = step ? step.graphics : [];
    }

    const drag = dragRef.current;
    const sel = selectionRef.current;

    // Draw graphics (applying live curve drag preview if active)
    for (const g of graphics) {
      const isSel = !pb.playing && sel.type === "graphic" && sel.id === g.id;
      if (drag?.kind === "curve_handle" && drag.id === g.id) {
        drawGraphicItem(ctx, { ...g, curveCtrl: drag.currPitch, curved: true }, tr, true, 1);
      } else {
        drawGraphicItem(ctx, g, tr, isSel, reveal);
      }
    }

    // Ghost preview for arrow drag
    if (drag?.kind === "arrow_draw") {
      const ghostKind: Board2dGraphicKind =
        activeTool === "run_arrow" ? "run_arrow" : "pass_arrow";
      drawGraphicItem(
        ctx,
        {
          id: "_ghost",
          kind: ghostKind,
          pts: [drag.startPitch, drag.currPitch],
          curveCtrl: null,
          color: "#FFD166",
          dashed: ghostKind === "run_arrow",
          curved: false,
          opacity: 0.9,
          text: "",
        },
        tr,
        false,
        1
      );
    }

    // Ghost preview for multi-click zone / formation_line
    if (polyPtsRef.current.length > 0) {
      const pts = hoverPitchRef.current
        ? [...polyPtsRef.current, hoverPitchRef.current]
        : polyPtsRef.current;
      const gKind: Board2dGraphicKind =
        activeTool === "zone" ? "zone" : "formation_line";
      drawGraphicItem(
        ctx,
        {
          id: "_poly_ghost",
          kind: gKind,
          pts,
          curveCtrl: null,
          color: gKind === "zone" ? "#38BDF8" : "#FFD166",
          dashed: false,
          curved: false,
          opacity: 0.28,
          text: "",
        },
        tr,
        false,
        1
      );
    }

    // Draw player tokens (applying live drag preview)
    for (const tok of tokens) {
      const isSel = !pb.playing && sel.type === "token" && sel.id === tok.id;
      if (drag?.kind === "token" && drag.id === tok.id) {
        drawToken(ctx, { ...tok, x: drag.currPitch.x, y: drag.currPitch.y }, tr, true);
      } else {
        drawToken(ctx, tok, tr, isSel);
      }
    }

    // Draw ball (applying live drag preview)
    const bPos = drag?.kind === "ball" ? drag.currPitch : ballPos;
    drawBall(ctx, bPos.x, bPos.y, tr, !pb.playing && sel.type === "ball");
  }, [activeTool, evaluateAtTime]);

  // Re-render on prop changes & ResizeObserver
  useEffect(() => {
    renderCanvas();
  }, [board, activeStepIndex, selection, activeTool, renderCanvas]);

  useEffect(() => {
    const wrap = wrapRef.current;
    if (!wrap) return;
    const obs = new ResizeObserver(() => renderCanvas());
    obs.observe(wrap);
    return () => obs.disconnect();
  }, [renderCanvas]);

  // Clear pending polygon points when tool changes
  useEffect(() => {
    polyPtsRef.current = [];
    setTextDraft(null);
    renderCanvas();
  }, [activeTool, activeStepIndex, board.id, renderCanvas]);

  // 60fps requestAnimationFrame playback loop (ZERO React state updates inside rAF!)
  useEffect(() => {
    playbackRef.current.playing = isPlaying;
    if (!isPlaying) {
      renderCanvas();
      return;
    }

    let rafId = 0;
    playbackRef.current.lastTs = performance.now();

    const tick = (now: number) => {
      const pb = playbackRef.current;
      if (!pb.playing) return;
      const dt = Math.min(64, now - pb.lastTs);
      pb.lastTs = now;
      const total = Math.max(500, boardRef.current.totalDurationMs);
      pb.timeMs += dt * pb.speed;

      if (pb.timeMs >= total) {
        if (pb.loop) {
          pb.timeMs = pb.timeMs % total;
        } else {
          pb.timeMs = total;
          pb.playing = false;
          setIsPlaying(false);
        }
      }

      if (scrubberRef.current) {
        scrubberRef.current.value = String(Math.round(pb.timeMs));
      }
      if (timeLabelRef.current) {
        timeLabelRef.current.textContent = `${(pb.timeMs / 1000).toFixed(1)}s / ${(total / 1000).toFixed(1)}s`;
      }

      renderCanvas();
      if (pb.playing) {
        rafId = requestAnimationFrame(tick);
      }
    };

    rafId = requestAnimationFrame(tick);
    return () => cancelAnimationFrame(rafId);
  }, [isPlaying, renderCanvas]);

  // Sync scrubber when activeStepIndex changes while paused
  useEffect(() => {
    if (isPlaying) return;
    let startMs = 0;
    for (let i = 0; i < activeStepIndex && i < board.steps.length; i++) {
      startMs += Math.max(500, board.steps[i].durationMs);
    }
    playbackRef.current.timeMs = startMs;
    if (scrubberRef.current) {
      scrubberRef.current.value = String(Math.round(startMs));
    }
    if (timeLabelRef.current) {
      timeLabelRef.current.textContent = `${(startMs / 1000).toFixed(1)}s / ${(board.totalDurationMs / 1000).toFixed(1)}s`;
    }
  }, [activeStepIndex, board.steps, board.totalDurationMs, isPlaying]);

  const finishPolygon = useCallback(() => {
    const pts = polyPtsRef.current;
    polyPtsRef.current = [];
    if (activeTool === "zone" && pts.length >= 3) {
      onAddGraphic("zone", pts);
    } else if (activeTool === "formation_line" && pts.length >= 2) {
      onAddGraphic("formation_line", pts);
    }
    renderCanvas();
  }, [activeTool, onAddGraphic, renderCanvas]);

  // Keyboard shortcuts: Enter/Esc for polygon, Space for Play/Pause
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const tag = (e.target as HTMLElement | null)?.tagName;
      if (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT") return;
      if (e.key === "Escape" && polyPtsRef.current.length > 0) {
        polyPtsRef.current = [];
        renderCanvas();
      } else if (e.key === "Enter" && polyPtsRef.current.length >= 2) {
        finishPolygon();
      } else if (e.key === " ") {
        e.preventDefault();
        setIsPlaying((p) => !p);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [finishPolygon, renderCanvas]);

  const getPointerLocal = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect();
    return { x: e.clientX - rect.left, y: e.clientY - rect.top };
  };

  const onPointerDown = (e: React.PointerEvent<HTMLCanvasElement>) => {
    if (isPlaying) {
      setIsPlaying(false);
    }
    const tr = trRef.current;
    if (!tr) return;
    const screenPt = getPointerLocal(e);
    const pitchPt = screenToPitch(screenPt, tr);
    const step = board.steps[activeStepIndex];
    if (!step) return;

    if (activeTool === "add_player") {
      onAddToken(addPlayerTeam, pitchPt.x, pitchPt.y);
      return;
    }

    if (activeTool === "text_callout") {
      setTextDraft({
        screenX: screenPt.x,
        screenY: screenPt.y,
        pitchPt,
        value: "",
      });
      return;
    }

    if (activeTool === "pass_arrow" || activeTool === "run_arrow") {
      e.currentTarget.setPointerCapture(e.pointerId);
      dragRef.current = {
        kind: "arrow_draw",
        startPitch: pitchPt,
        currPitch: pitchPt,
      };
      renderCanvas();
      return;
    }

    if (activeTool === "zone" || activeTool === "formation_line") {
      polyPtsRef.current = [...polyPtsRef.current, pitchPt];
      renderCanvas();
      return;
    }

    // Select tool hit-testing:
    // 1. Midpoint curve handle (12px radius) of selected arrow
    if (selection.type === "graphic") {
      const selG = step.graphics.find((g) => g.id === selection.id);
      if (
        selG &&
        (selG.kind === "pass_arrow" || selG.kind === "run_arrow") &&
        selG.pts.length >= 2
      ) {
        const p0 = pitchToScreen(selG.pts[0], tr);
        const p1 = pitchToScreen(selG.pts[selG.pts.length - 1], tr);
        const ctrl = selG.curveCtrl ? pitchToScreen(selG.curveCtrl, tr) : null;
        const mid = ctrl
          ? quadBezier(p0, ctrl, p1, 0.5)
          : { x: (p0.x + p1.x) * 0.5, y: (p0.y + p1.y) * 0.5 };
        if (Math.hypot(screenPt.x - mid.x, screenPt.y - mid.y) <= 12) {
          e.currentTarget.setPointerCapture(e.pointerId);
          dragRef.current = {
            kind: "curve_handle",
            id: selG.id,
            startPitch: pitchPt,
            currPitch: pitchPt,
          };
          return;
        }
      }
    }

    // 2. Ball hit-test
    const ballScreen = pitchToScreen(step.ball, tr);
    if (Math.hypot(screenPt.x - ballScreen.x, screenPt.y - ballScreen.y) <= 13) {
      onSelect({ type: "ball" });
      e.currentTarget.setPointerCapture(e.pointerId);
      dragRef.current = {
        kind: "ball",
        startPitch: pitchPt,
        currPitch: pitchPt,
      };
      return;
    }

    // 3. Player token hit-test (top-most first)
    for (let i = step.tokens.length - 1; i >= 0; i--) {
      const tok = step.tokens[i];
      const sp = pitchToScreen({ x: tok.x, y: tok.y }, tr);
      if (Math.hypot(screenPt.x - sp.x, screenPt.y - sp.y) <= 20) {
        onSelect({ type: "token", id: tok.id });
        e.currentTarget.setPointerCapture(e.pointerId);
        dragRef.current = {
          kind: "token",
          id: tok.id,
          startPitch: pitchPt,
          currPitch: { x: tok.x, y: tok.y },
        };
        return;
      }
    }

    // 4. Graphics hit-test
    for (let i = step.graphics.length - 1; i >= 0; i--) {
      const g = step.graphics[i];
      const sPts = g.pts.map((p) => pitchToScreen(p, tr));
      if (g.kind === "text_callout" && sPts.length > 0) {
        if (
          Math.abs(screenPt.x - sPts[0].x) <= 44 &&
          Math.abs(screenPt.y - sPts[0].y) <= 16
        ) {
          onSelect({ type: "graphic", id: g.id });
          return;
        }
      } else if (sPts.length >= 2) {
        // Point-to-segment distance check
        let hit = false;
        for (let k = 0; k < sPts.length - 1; k++) {
          const a = sPts[k];
          const b = sPts[k + 1];
          const dx = b.x - a.x;
          const dy = b.y - a.y;
          const len2 = Math.max(1, dx * dx + dy * dy);
          const proj = Math.max(
            0,
            Math.min(1, ((screenPt.x - a.x) * dx + (screenPt.y - a.y) * dy) / len2)
          );
          const px = a.x + proj * dx;
          const py = a.y + proj * dy;
          if (Math.hypot(screenPt.x - px, screenPt.y - py) <= 12) {
            hit = true;
            break;
          }
        }
        if (hit) {
          onSelect({ type: "graphic", id: g.id });
          return;
        }
      }
    }

    onSelect({ type: "none" });
  };

  const onPointerMove = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const tr = trRef.current;
    if (!tr) return;
    const screenPt = getPointerLocal(e);
    const pitchPt = screenToPitch(screenPt, tr);

    if (dragRef.current) {
      dragRef.current.currPitch = pitchPt;
      renderCanvas();
    } else if (polyPtsRef.current.length > 0) {
      hoverPitchRef.current = pitchPt;
      renderCanvas();
    }
  };

  const onPointerUp = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const drag = dragRef.current;
    if (!drag) return;
    dragRef.current = null;
    if (e.currentTarget.hasPointerCapture(e.pointerId)) {
      e.currentTarget.releasePointerCapture(e.pointerId);
    }

    if (drag.kind === "token" && drag.id) {
      onMoveTokenCommit(drag.id, drag.currPitch.x, drag.currPitch.y);
    } else if (drag.kind === "ball") {
      onMoveBallCommit(drag.currPitch.x, drag.currPitch.y);
    } else if (drag.kind === "curve_handle" && drag.id) {
      onUpdateGraphicCurveCommit(drag.id, drag.currPitch);
    } else if (drag.kind === "arrow_draw") {
      const dist = Math.hypot(
        drag.currPitch.x - drag.startPitch.x,
        drag.currPitch.y - drag.startPitch.y
      );
      if (dist >= 1.5) {
        const gKind: Board2dGraphicKind =
          activeTool === "run_arrow" ? "run_arrow" : "pass_arrow";
        onAddGraphic(gKind, [drag.startPitch, drag.currPitch]);
      }
    }
    renderCanvas();
  };

  const onDoubleClick = () => {
    if (activeTool === "zone" || activeTool === "formation_line") {
      finishPolygon();
    }
  };

  const commitTextDraft = () => {
    if (!textDraft) return;
    const val = textDraft.value.trim();
    if (val) {
      onAddGraphic("text_callout", [textDraft.pitchPt], val);
    }
    setTextDraft(null);
  };

  const handleScrub = (valMs: number) => {
    playbackRef.current.timeMs = valMs;
    if (timeLabelRef.current) {
      timeLabelRef.current.textContent = `${(valMs / 1000).toFixed(1)}s / ${(board.totalDurationMs / 1000).toFixed(1)}s`;
    }
    if (!isPlaying) {
      const ev = evaluateAtTime(board, valMs);
      if (ev.stepIdx !== activeStepIndex) {
        onSelectStep(ev.stepIdx);
      }
      renderCanvas();
    }
  };

  return (
    <section className="flex min-w-0 flex-1 flex-col bg-(--rl-bg-canvas)">
      {/* Compact Playback & Undo Bar */}
      <div className="flex h-11 shrink-0 items-center justify-between gap-3 border-b border-(--rl-border-subtle) bg-(--rl-bg-surface) px-3">
        <div className="flex items-center gap-1.5">
          <button
            type="button"
            className="rl-btn rl-btn-primary px-3 py-1 text-xs"
            onClick={() => setIsPlaying((p) => !p)}
            title={t("tooltips.board2d_play_desc")}
          >
            {isPlaying
              ? t("board2d_v2.pause")
              : t("board2d_v2.play")}
          </button>

          <button
            type="button"
            className={`rl-btn px-2 py-1 text-xs ${
              loopEnabled ? "border-(--rl-accent) bg-(--rl-accent-soft)" : ""
            }`}
            onClick={() => setLoopEnabled((l) => !l)}
            title={t("board2d_v2.loop_tip")}
          >
            {t("board2d_v2.loop")}
          </button>

          <div className="ml-1 flex items-center rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-0.5">
            {([0.5, 1, 1.5] as const).map((sp) => (
              <button
                key={sp}
                type="button"
                onClick={() => setSpeed(sp)}
                className={`tabular-nums rounded px-1.5 py-0.5 text-xs font-medium ${
                  speed === sp
                    ? "bg-(--rl-accent) text-white"
                    : "text-(--rl-text-secondary) hover:text-(--rl-text-primary)"
                }`}
              >
                {sp}x
              </button>
            ))}
          </div>
        </div>

        {/* Imperative Scrubber (zero React re-renders during playback) */}
        <div className="flex flex-1 items-center gap-2">
          <input
            ref={scrubberRef}
            type="range"
            min={0}
            max={Math.max(500, board.totalDurationMs)}
            defaultValue={0}
            onChange={(e) => handleScrub(Number(e.target.value))}
            className="accent-(--rl-accent) h-1.5 flex-1 cursor-pointer"
            aria-label={t("board2d_v2.scrubber")}
          />
          <span
            ref={timeLabelRef}
            className="tabular-nums w-24 text-right text-xs text-(--rl-text-secondary)"
          >
            0.0s / {(board.totalDurationMs / 1000).toFixed(1)}s
          </span>
        </div>

        <div className="flex items-center gap-1">
          <button
            type="button"
            className="rl-btn px-2 py-1 text-xs disabled:opacity-40"
            disabled={!canUndo}
            onClick={onUndo}
            title="Undo (Ctrl+Z)"
          >
            {t("board2d_v2.undo")}
          </button>
          <button
            type="button"
            className="rl-btn px-2 py-1 text-xs disabled:opacity-40"
            disabled={!canRedo}
            onClick={onRedo}
            title="Redo (Ctrl+Y)"
          >
            {t("board2d_v2.redo")}
          </button>
        </div>
      </div>

      {/* Interactive 60fps HTML5 Pitch Canvas */}
      <div ref={wrapRef} className="relative min-h-0 flex-1 overflow-hidden">
        <canvas
          ref={canvasRef}
          onPointerDown={onPointerDown}
          onPointerMove={onPointerMove}
          onPointerUp={onPointerUp}
          onDoubleClick={onDoubleClick}
          className={`block h-full w-full touch-none ${
            activeTool === "select" ? "cursor-default" : "cursor-crosshair"
          }`}
        />

        {/* Inline Floating Text Callout Input */}
        {textDraft && (
          <input
            type="text"
            autoFocus
            value={textDraft.value}
            onChange={(e) =>
              setTextDraft((prev) =>
                prev ? { ...prev, value: e.target.value } : null
              )
            }
            onBlur={commitTextDraft}
            onKeyDown={(e) => {
              if (e.key === "Enter") {
                e.preventDefault();
                commitTextDraft();
              } else if (e.key === "Escape") {
                setTextDraft(null);
              }
            }}
            placeholder={t("board2d_v2.note_placeholder")}
            style={{
              left: `${Math.max(12, textDraft.screenX - 72)}px`,
              top: `${Math.max(12, textDraft.screenY - 16)}px`,
            }}
            className="absolute z-20 w-36 rounded-md border border-(--rl-accent) bg-(--rl-bg-surface) px-2 py-1 text-xs text-(--rl-text-primary) shadow-lg outline-none"
          />
        )}
      </div>
    </section>
  );
}
