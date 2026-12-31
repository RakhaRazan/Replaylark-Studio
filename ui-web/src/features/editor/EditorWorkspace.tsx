import { lazy, Suspense, useCallback, useEffect, useRef, useState } from "react";
import {
  rpcBridge,
  type BrandingStatePayload,
  type EffectDescriptorItem,
  type EditorToolId,
  type FrameScenePayload,
  type MonitorZoomMode,
  type PitchModeId,
  type SceneDimmingState,
  type TimelineSequencePayload,
  type TrackingCompleteEvent,
  type TrackingProgressEvent,
  type TurfKeyingState,
  type ViewportCompositionMode,
} from "../../bridge/rpc";
import { TransportBar } from "../../components/TransportBar";
import type {
  EditDomain,
  ResolvedTheme,
  ToastKind,
} from "../../stores/appStore";
import { ProTimeline } from "../timeline/ProTimeline";
import { AudioVuMeter } from "./AudioVuMeter";
import { CanvasHud } from "./CanvasHud";
import { EditorInspector } from "./EditorInspector";
import { EditorLeftDrawer, type LeftDrawerTabId } from "./EditorLeftDrawer";
import { MiniToolbar } from "./MiniToolbar";
import { PitchModeHeader } from "./PitchModeHeader";
import { TransformGizmo } from "./TransformGizmo";

const ExportModal = lazy(() => import("../timeline/ExportModal"));

const EMPTY_SEQUENCE: TimelineSequencePayload = {
  sequenceId: "seq_main",
  name: "Main Sequence",
  totalDurationMs: 60000,
  tracks: [
    { index: 0, id: "video", label: "Video" },
    { index: 1, id: "stop_frame", label: "Stop-Frame" },
    { index: 2, id: "matte_board2d", label: "Matte / Board2D" },
    { index: 3, id: "telestration", label: "Telestration" },
    { index: 4, id: "text_logo", label: "Text / Logo" },
    { index: 5, id: "music", label: "Music" },
    { index: 6, id: "voice_over", label: "Voice-Over" },
  ],
  strips: [],
  cameraKeyframes: [],
  excitementCurve: [],
  audioDucking: {
    enabled: true,
    duck_db: -12,
    video_bed_duck_db: -6,
    attack_ms: 120,
    release_ms: 350,
    voice_threshold_db: -36,
  },
  canUndo: false,
  canRedo: false,
  voiceOverRecording: false,
};

const EMPTY_SCENE: FrameScenePayload = {
  timeMs: 0,
  videoWidth: 1280,
  videoHeight: 720,
  pitchMode: "2d",
  calibrated: false,
  manualPoints: [],
  turfKeying: {
    enabled: true,
    hueMin: 28,
    hueMax: 92,
    satMin: 40,
    valMin: 35,
    softness: 0.12,
  },
  dimming: { enabled: false, opacity: 0.45, feather_px: 36 },
  canUndo: false,
  canRedo: false,
  objects: [],
};

const EMPTY_BRANDING: BrandingStatePayload = {
  lowerThirds: [],
  watermark: {
    enabled: false,
    image_path: "",
    corner: "top_right",
    opacity: 0.65,
    scale_pct: 10,
  },
};

const TOOL_SHORTCUTS: Record<string, EditorToolId> = {
  v: "select",
  "1": "player_ring",
  "2": "spotlight",
  "3": "arrow_path",
  "4": "zone_polygon",
  "5": "ruler_measure",
  "6": "offside_line",
  "7": "connected_line",
  "8": "text_callout",
  "9": "magnifier",
};

export interface EditorWorkspaceProps {
  projectId: string;
  viewportMode: ViewportCompositionMode;
  hardwareTier: 0 | 1 | 2;
  resolvedTheme: ResolvedTheme;
  lastEditDomain: EditDomain;
  onSetEditDomain: (domain: EditDomain) => void;
  acquireAirspaceLock: (id: string) => void;
  releaseAirspaceLock: (id: string) => void;
  inMs?: number | null;
  outMs?: number | null;
  onSetInMs?: (ms: number) => void;
  onSetOutMs?: (ms: number) => void;
  stageRef: React.RefObject<HTMLDivElement | null>;
  onPushToast: (message: string, kind?: ToastKind) => void;
}

export default function EditorWorkspace({
  projectId,
  viewportMode,
  hardwareTier,
  resolvedTheme,
  lastEditDomain,
  onSetEditDomain,
  acquireAirspaceLock,
  releaseAirspaceLock,
  inMs,
  outMs,
  onSetInMs,
  onSetOutMs,
  stageRef,
  onPushToast,
}: EditorWorkspaceProps) {
  const [scene, setScene] = useState<FrameScenePayload>(EMPTY_SCENE);
  const [branding, setBranding] = useState<BrandingStatePayload>(EMPTY_BRANDING);
  const [sequence, setSequence] = useState<TimelineSequencePayload>(EMPTY_SEQUENCE);
  const [exportOpen, setExportOpen] = useState(false);
  const [selectedStripId, setSelectedStripId] = useState<string | null>(null);
  const [selectedOverlapId, setSelectedOverlapId] = useState<string | null>(null);
  const [gizmoActive, setGizmoActive] = useState(false);
  const [autoKeyframe, setAutoKeyframe] = useState(false);
  const [effectDescriptors, setEffectDescriptors] = useState<EffectDescriptorItem[]>([]);
  const [activeTool, setActiveTool] = useState<EditorToolId>("select");
  const [leftDrawerTab, setLeftDrawerTab] = useState<LeftDrawerTabId>("drawing");
  const [isCompactViewport, setIsCompactViewport] = useState(() =>
    typeof window !== "undefined" ? window.innerWidth < 1440 : false
  );
  const [selectedIds, setSelectedIds] = useState<string[]>([]);
  const [calibratingManual, setCalibratingManual] = useState(false);
  const [monitorZoom, setMonitorZoom] = useState<MonitorZoomMode>("fit");
  const [safeAreaEnabled, setSafeAreaEnabled] = useState(false);
  const [ruleOfThirdsEnabled, setRuleOfThirdsEnabled] = useState(false);
  const [reanchoringObjectId, setReanchoringObjectId] = useState<string | null>(
    null
  );
  const [trackingProgress, setTrackingProgress] = useState<{
    objectId: string;
    progress: number;
  } | null>(null);

  const stageWrapRef = useRef<HTMLDivElement | null>(null);
  const playheadMsRef = useRef<number>(0);

  // Register ExportModal with centralized ref-counted airspace lock (QW-1)
  useEffect(() => {
    if (exportOpen) acquireAirspaceLock("export");
    else releaseAirspaceLock("export");
    return () => releaseAirspaceLock("export");
  }, [exportOpen, acquireAirspaceLock, releaseAirspaceLock]);

  // Responsive <1440px viewport guard for collapsible Media Bin + Inspector auto-compaction
  useEffect(() => {
    const onResize = () => setIsCompactViewport(window.innerWidth < 1440);
    window.addEventListener("resize", onResize);
    return () => window.removeEventListener("resize", onResize);
  }, []);

  const refreshScene = useCallback(async () => {
    try {
      const [sc, br, seq, reg] = await Promise.all([
        rpcBridge.invoke<FrameScenePayload>("telestration.getFrameScene", {
          timeMs: playheadMsRef.current,
        }),
        rpcBridge.invoke<BrandingStatePayload>("branding.getState"),
        rpcBridge.invoke<TimelineSequencePayload>("timeline.getSequence"),
        rpcBridge.invoke<{ descriptors?: EffectDescriptorItem[] }>("effects.listRegistry"),
      ]);
      if (sc && Array.isArray(sc.objects)) setScene(sc);
      if (br && br.watermark) setBranding(br);
      if (seq && Array.isArray(seq.tracks)) setSequence(seq);
      if (reg && Array.isArray(reg.descriptors)) setEffectDescriptors(reg.descriptors);
    } catch {
      // Ignore
    }
  }, []);

  useEffect(() => {
    void refreshScene();
    const unsubTimeline = rpcBridge.subscribeTelemetry<TimelineSequencePayload>(
      "timeline.changed",
      (seq) => {
        if (seq && Array.isArray(seq.tracks)) {
          setSequence(seq);
        }
      }
    );
    return () => {
      unsubTimeline();
    };
  }, [projectId, refreshScene]);

  // Listen to background ClassicalTracker push events
  useEffect(() => {
    const unsubProg = rpcBridge.subscribeTelemetry<TrackingProgressEvent>(
      "tracking.progress",
      (ev) => {
        setTrackingProgress({ objectId: ev.objectId, progress: ev.progress });
      }
    );
    const unsubDone = rpcBridge.subscribeTelemetry<TrackingCompleteEvent>(
      "tracking.complete",
      (ev) => {
        setTrackingProgress(null);
        if (ev.ok) {
          onPushToast(
            ev.cancelled
              ? "Player tracking cancelled"
              : `Tracked ${ev.framesTracked ?? 0} frames`,
            ev.cancelled ? "info" : "success"
          );
          void refreshScene();
        } else if (ev.error) {
          onPushToast(ev.error, "error");
        }
      }
    );
    return () => {
      unsubProg();
      unsubDone();
    };
  }, [onPushToast, refreshScene]);

  const handleDuplicate = useCallback(
    async (ids: string[]) => {
      if (ids.length === 0) return;
      onSetEditDomain("editor");
      try {
        const res = await rpcBridge.invoke<{
          newIds?: string[];
          scene?: FrameScenePayload;
        }>("telestration.duplicateObjects", { ids });
        if (res.scene) setScene(res.scene);
        if (res.newIds && res.newIds.length > 0) setSelectedIds(res.newIds);
      } catch {
        // Ignore
      }
    },
    [onSetEditDomain]
  );

  const handleDelete = useCallback(
    async (ids: string[]) => {
      if (ids.length === 0) return;
      onSetEditDomain("editor");
      try {
        const res = await rpcBridge.invoke<{ scene?: FrameScenePayload }>(
          "telestration.deleteObjects",
          { ids }
        );
        if (res.scene) setScene(res.scene);
        setSelectedIds((prev) => prev.filter((id) => !ids.includes(id)));
      } catch {
        // Ignore
      }
    },
    [onSetEditDomain]
  );

  // Editor keyboard shortcuts: V/1-9 tools, Ctrl+D duplicate, Del/Backspace delete, context-aware Ctrl+Z/Y undo/redo
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const target = e.target as HTMLElement | null;
      if (
        target &&
        (target.tagName === "INPUT" ||
          target.tagName === "TEXTAREA" ||
          target.tagName === "SELECT" ||
          target.isContentEditable)
      ) {
        return;
      }

      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "d") {
        e.preventDefault();
        void handleDuplicate(selectedIds);
        return;
      }
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "z") {
        e.preventDefault();
        const isRedo = e.shiftKey;
        if (lastEditDomain === "timeline") {
          void rpcBridge
            .invoke<{ sequence?: TimelineSequencePayload }>(
              isRedo ? "timeline.redo" : "timeline.undo"
            )
            .then((res) => {
              if (res.sequence) setSequence(res.sequence);
            })
            .catch(() => {});
        } else {
          void rpcBridge
            .invoke<{ scene?: FrameScenePayload }>(
              isRedo ? "editor.redo" : "editor.undo"
            )
            .then((res) => {
              if (res.scene) setScene(res.scene);
            })
            .catch(() => {});
        }
        return;
      }
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "y") {
        e.preventDefault();
        if (lastEditDomain === "timeline") {
          void rpcBridge
            .invoke<{ sequence?: TimelineSequencePayload }>("timeline.redo")
            .then((res) => {
              if (res.sequence) setSequence(res.sequence);
            })
            .catch(() => {});
        } else {
          void rpcBridge
            .invoke<{ scene?: FrameScenePayload }>("editor.redo")
            .then((res) => {
              if (res.scene) setScene(res.scene);
            })
            .catch(() => {});
        }
        return;
      }
      if (e.key === "Delete" || e.key === "Backspace") {
        if (selectedIds.length > 0) {
          e.preventDefault();
          void handleDelete(selectedIds);
        }
        return;
      }

      if (!e.ctrlKey && !e.altKey && !e.metaKey) {
        const mapped = TOOL_SHORTCUTS[e.key.toLowerCase()];
        if (mapped) {
          e.preventDefault();
          onSetEditDomain("editor");
          setActiveTool(mapped);
          setCalibratingManual(false);
          setReanchoringObjectId(null);
        }
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [handleDelete, handleDuplicate, lastEditDomain, onSetEditDomain, selectedIds]);

  const handleCreateObject = async (
    type: Exclude<EditorToolId, "select">,
    coords: Record<string, unknown>
  ) => {
    onSetEditDomain("editor");
    try {
      const res = await rpcBridge.invoke<{
        object?: { id: string };
        scene?: FrameScenePayload;
      }>("telestration.createObject", {
        type,
        coords,
        timeMs: playheadMsRef.current,
      });
      if (res.scene) setScene(res.scene);
      if (res.object?.id) setSelectedIds([res.object.id]);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to create graphic",
        "error"
      );
    }
  };

  const handleUpdateObjects = async (
    ids: string[],
    patch: Record<string, unknown>,
    coalesceKey?: string
  ) => {
    if (ids.length === 0) return;
    onSetEditDomain("editor");
    try {
      const res = await rpcBridge.invoke<{ scene?: FrameScenePayload }>(
        "telestration.updateObjects",
        { ids, patch, coalesceKey, timeMs: playheadMsRef.current }
      );
      if (res.scene) setScene(res.scene);
    } catch {
      // Ignore
    }
  };

  const handleMoveHandle = (
    id: string,
    handleIndex: number,
    x: number,
    y: number,
    commit: boolean
  ) => {
    onSetEditDomain("editor");
    void rpcBridge
      .invoke<{ scene?: FrameScenePayload }>("telestration.setControlHandle", {
        id,
        handleIndex,
        x,
        y,
        commit,
      })
      .then((res) => {
        if (res.scene) setScene(res.scene);
      })
      .catch(() => {});
  };

  const handlePromoteArrowMidpoint = async (
    id: string,
    x: number,
    y: number
  ): Promise<number> => {
    try {
      const res = await rpcBridge.invoke<{
        handleIndex?: number;
        scene?: FrameScenePayload;
      }>("telestration.promoteArrowMidpoint", { id, x, y });
      if (res.scene) setScene(res.scene);
      return res.handleIndex ?? -1;
    } catch {
      return -1;
    }
  };

  const handleSetPitchMode = async (mode: PitchModeId) => {
    try {
      const res = await rpcBridge.invoke<{ scene?: FrameScenePayload }>(
        "pitch.setMode",
        { mode }
      );
      if (res.scene) setScene(res.scene);
      if (mode === "2d") setCalibratingManual(false);
    } catch {
      // Ignore
    }
  };

  const handleAutoCalibrate = async () => {
    try {
      const res = await rpcBridge.invoke<{
        calibrated?: boolean;
        scene?: FrameScenePayload;
      }>("pitch.autoCalibrate");
      if (res.scene) setScene(res.scene);
      setCalibratingManual(false);
      onPushToast("3D Pitch homography calibrated", "success");
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Auto-calibration failed",
        "error"
      );
    }
  };

  const handlePlaceManualPoint = async (index: number, x: number, y: number) => {
    try {
      const res = await rpcBridge.invoke<{
        calibrated?: boolean;
        pointCount?: number;
        scene?: FrameScenePayload;
      }>("pitch.setManualPoint", { index, x, y });
      if (res.scene) setScene(res.scene);
      if (res.calibrated) {
        setCalibratingManual(false);
        onPushToast("4-Point 3D Pitch calibration complete", "success");
      }
    } catch {
      // Ignore
    }
  };

  const handleUpdateDimming = async (patch: Partial<SceneDimmingState>) => {
    const next = { ...scene.dimming, ...patch };
    try {
      const res = await rpcBridge.invoke<{ scene?: FrameScenePayload }>(
        "telestration.setSceneDimming",
        {
          enabled: next.enabled,
          opacity: next.opacity,
          featherPx: next.feather_px,
        }
      );
      if (res.scene) setScene(res.scene);
    } catch {
      // Ignore
    }
  };

  const handleUpdateTurfKeying = async (patch: Partial<TurfKeyingState>) => {
    const next = { ...scene.turfKeying, ...patch };
    try {
      const res = await rpcBridge.invoke<{ scene?: FrameScenePayload }>(
        "pitch.setTurfKeying",
        next
      );
      if (res.scene) setScene(res.scene);
    } catch {
      // Ignore
    }
  };

  const toggleGizmoMode = useCallback(
    (nextActive: boolean, stripIdOverride?: string | null) => {
      const targetStrip = stripIdOverride ?? selectedStripId;
      setGizmoActive(nextActive);
      if (nextActive) {
        setActiveTool("select");
        setCalibratingManual(false);
        setReanchoringObjectId(null);
      }
      void rpcBridge
        .invoke("transform.setGizmoActive", {
          active: nextActive,
          stripId: targetStrip ?? "",
          autoKeyframe,
        })
        .catch(() => {});
    },
    [autoKeyframe, selectedStripId]
  );

  const toggleAutoKeyframeMode = useCallback(() => {
    setAutoKeyframe((prev) => {
      const next = !prev;
      void rpcBridge
        .invoke("transform.setGizmoActive", {
          active: gizmoActive,
          stripId: selectedStripId ?? "",
          autoKeyframe: next,
        })
        .catch(() => {});
      return next;
    });
  }, [gizmoActive, selectedStripId]);

  const selectedObjects = scene.objects.filter((o) =>
    selectedIds.includes(o.id)
  );
  const isChildHwnd = viewportMode === "child_hwnd_fallback";

  return (
    <div className="flex min-h-0 flex-1 bg-transparent">
      {/* Left 52px Rail + Collapsible 240px Drawer (Drawing / Media Bin / FX) */}
      <EditorLeftDrawer
        projectId={projectId}
        activeTab={leftDrawerTab}
        activeTool={activeTool}
        selectedStripId={selectedStripId}
        selectedOverlapId={selectedOverlapId ?? sequence.overlaps?.[0]?.id ?? null}
        onSelectTab={setLeftDrawerTab}
        onSelectTool={(tool) => {
          onSetEditDomain("editor");
          if (gizmoActive) toggleGizmoMode(false);
          setActiveTool(tool);
          setCalibratingManual(false);
          setReanchoringObjectId(null);
        }}
        onSequenceChange={setSequence}
        onPushToast={onPushToast}
        onActivateGizmoForStrip={(sid) => toggleGizmoMode(true, sid)}
      />

      {/* Center Column: Pitch Mode Header + Video Stage / Vector HUD + TransportBar */}
      <div className="flex min-w-0 flex-1 flex-col bg-transparent">
        <PitchModeHeader
          pitchMode={scene.pitchMode}
          calibrated={scene.calibrated}
          calibratingManual={calibratingManual}
          turfKeyEnabled={scene.turfKeying.enabled}
          dimmingEnabled={scene.dimming.enabled}
          gizmoActive={gizmoActive}
          autoKeyframe={autoKeyframe}
          onToggleGizmo={() => toggleGizmoMode(!gizmoActive)}
          onToggleAutoKeyframe={toggleAutoKeyframeMode}
          videoWidth={scene.videoWidth}
          videoHeight={scene.videoHeight}
          monitorZoom={monitorZoom}
          safeAreaEnabled={safeAreaEnabled}
          ruleOfThirdsEnabled={ruleOfThirdsEnabled}
          onChangeMonitorView={(next) => {
            setMonitorZoom(next.zoomMode);
            setSafeAreaEnabled(next.safeArea);
            setRuleOfThirdsEnabled(next.ruleOfThirds);
            void rpcBridge.invoke("viewport.setMonitorView", next).catch(() => {});
          }}
          viewportMode={viewportMode}
          activeTool={activeTool}
          onSubmitDockedTextCallout={(text) => {
            void handleCreateObject("text_callout", { x: 0.5, y: 0.5, text });
            setActiveTool("select");
          }}
          onCancelDockedTextCallout={() => setActiveTool("select")}
          onSetPitchMode={(m) => {
            onSetEditDomain("editor");
            void handleSetPitchMode(m);
          }}
          onAutoCalibrate={() => {
            onSetEditDomain("editor");
            void handleAutoCalibrate();
          }}
          onToggleManualCalibration={() => {
            onSetEditDomain("editor");
            setCalibratingManual((prev) => !prev);
          }}
          onResetCalibration={() => {
            onSetEditDomain("editor");
            void rpcBridge
              .invoke<{ scene?: FrameScenePayload }>("pitch.resetCalibration")
              .then((res) => {
                if (res.scene) setScene(res.scene);
              });
          }}
          onToggleTurfKey={() => {
            onSetEditDomain("editor");
            void handleUpdateTurfKeying({ enabled: !scene.turfKeying.enabled });
          }}
          onToggleDimming={() => {
            onSetEditDomain("editor");
            void handleUpdateDimming({ enabled: !scene.dimming.enabled });
          }}
        />

        {/* In 2015 Child-HWND mode, dock MiniToolbar cleanly ABOVE GL cutout */}
        {isChildHwnd && selectedObjects.length > 0 && (
          <MiniToolbar
            selectedObjects={selectedObjects}
            viewportMode={viewportMode}
            onRecolor={(hex) =>
              void handleUpdateObjects(selectedIds, { primary_color: hex })
            }
            onToggleDashed={() => {
              const s = selectedObjects[0];
              if (s) {
                void handleUpdateObjects([s.id], { dashed: !s.style.dashed });
              }
            }}
            onSetMagnifierZoom={(z) =>
              void handleUpdateObjects(selectedIds, { zoom_factor: z })
            }
            onAdjustSize={(d) => {
              const s = selectedObjects[0];
              if (s) {
                void handleUpdateObjects([s.id], {
                  diameter_m: Math.max(0.6, s.style.diameter_m + d),
                });
              }
            }}
            onDuplicate={() => void handleDuplicate(selectedIds)}
            onDelete={() => void handleDelete(selectedIds)}
          />
        )}

        <div className="flex min-h-0 flex-1 bg-transparent">
          <main
            ref={stageWrapRef}
            className="relative flex min-h-0 min-w-0 flex-1 flex-col bg-transparent"
          >
            <div
              ref={stageRef}
              className="min-h-0 w-full flex-1 bg-transparent"
              data-tour="viewport-stage"
            />

          <CanvasHud
            viewportMode={viewportMode}
            activeTool={activeTool}
            objects={scene.objects}
            selectedIds={selectedIds}
            calibratingManual={calibratingManual}
            manualPoints={scene.manualPoints}
            reanchoringObjectId={reanchoringObjectId}
            acquireAirspaceLock={acquireAirspaceLock}
            releaseAirspaceLock={releaseAirspaceLock}
            onSelectIds={(ids) => {
              onSetEditDomain("editor");
              setSelectedIds(ids);
            }}
            onCreateObject={handleCreateObject}
            onMoveHandle={handleMoveHandle}
            onPromoteArrowMidpoint={handlePromoteArrowMidpoint}
            onDragSelectedDelta={(dx, dy, coalesceKey) =>
              void handleUpdateObjects(
                selectedIds,
                { deltaNorm: { dx, dy } },
                coalesceKey
              )
            }
            onUpdateText={(id, text) => void handleUpdateObjects([id], { text })}
            onPlaceManualPoint={(idx, x, y) =>
              void handlePlaceManualPoint(idx, x, y)
            }
            onReanchorAt={(objectId, x, y) => {
              setReanchoringObjectId(null);
              void rpcBridge
                .invoke<{ scene?: FrameScenePayload }>(
                  "tracking.reanchorPosition",
                  { objectId, x, y, timeMs: playheadMsRef.current }
                )
                .then((res) => {
                  if (res.scene) setScene(res.scene);
                  onPushToast("Player position re-anchored", "success");
                });
            }}
            onReturnToSelect={() => setActiveTool("select")}
          />

          {/* Phase E4: DirectComposition SVG Transform2D Gizmo (child_hwnd_fallback draws in GL) */}
          {!isChildHwnd && gizmoActive && (
            <TransformGizmo
              active={gizmoActive}
              stripId={selectedStripId}
              autoKeyframe={autoKeyframe}
              playheadMsRef={playheadMsRef}
              onSequenceChange={setSequence}
            />
          )}

          {/* In DirectComposition mode, float MiniToolbar over selected object */}
          {!isChildHwnd && selectedObjects.length > 0 && (
            <MiniToolbar
              selectedObjects={selectedObjects}
              viewportMode={viewportMode}
              onRecolor={(hex) =>
                void handleUpdateObjects(selectedIds, { primary_color: hex })
              }
              onToggleDashed={() => {
                const s = selectedObjects[0];
                if (s) {
                  void handleUpdateObjects([s.id], { dashed: !s.style.dashed });
                }
              }}
              onSetMagnifierZoom={(z) =>
                void handleUpdateObjects(selectedIds, { zoom_factor: z })
              }
              onAdjustSize={(d) => {
                const s = selectedObjects[0];
                if (s) {
                  void handleUpdateObjects([s.id], {
                    diameter_m: Math.max(0.6, s.style.diameter_m + d),
                  });
                }
              }}
              onDuplicate={() => void handleDuplicate(selectedIds)}
              onDelete={() => void handleDelete(selectedIds)}
            />
          )}

            <TransportBar
              viewportMode={viewportMode}
              hardwareTier={hardwareTier}
              stageContainerRef={stageWrapRef}
              playheadMsRef={playheadMsRef}
              inMs={inMs}
              outMs={outMs}
              onSetInMs={onSetInMs}
              onSetOutMs={onSetOutMs}
            />
          </main>

          {/* Slim 28px Stereo VU Meter strictly outside gl_hwnd_ cutout */}
          <AudioVuMeter resolvedTheme={resolvedTheme} />
        </div>

        {/* 7-Track Pro NLE Timeline with Waveforms, Speed Ramps, Zoom Keyframes, Transitions, & VO */}
        <ProTimeline
          sequence={sequence}
          viewportMode={viewportMode}
          resolvedTheme={resolvedTheme}
          playheadMsRef={playheadMsRef}
          inMs={inMs}
          outMs={outMs}
          onSetInMs={onSetInMs}
          onSetOutMs={onSetOutMs}
          acquireAirspaceLock={acquireAirspaceLock}
          releaseAirspaceLock={releaseAirspaceLock}
          onDomainActive={() => onSetEditDomain("timeline")}
          onSequenceChange={setSequence}
          onSelectStripId={(id) => {
            setSelectedStripId(id);
            if (id) {
              setSelectedIds([]);
              if (gizmoActive) {
                void rpcBridge
                  .invoke("transform.setGizmoActive", {
                    active: true,
                    stripId: id,
                    autoKeyframe,
                  })
                  .catch(() => {});
              }
            }
          }}
          onSelectOverlapId={(oid) => setSelectedOverlapId(oid)}
          onSelectTelestrationId={(id) => {
            setSelectedStripId(null);
            onSetEditDomain("editor");
            setSelectedIds([id]);
          }}
          onOpenExportModal={() => setExportOpen(true)}
          onPushToast={onPushToast}
        />
      </div>

      {/* Lazy-Loaded Disk-Streaming Export Modal */}
      {exportOpen && (
        <Suspense fallback={null}>
          <ExportModal
            open={exportOpen}
            hardwareTier={hardwareTier}
            activeFeatures={{
              hasSpeedRamps: sequence.strips.some((s) => s.speedRamps.length > 0),
              hasZoomKeyframes: sequence.cameraKeyframes.length > 0,
              hasTransitions: sequence.strips.some(
                (s) =>
                  (s.transitionIn?.type && s.transitionIn.type !== "none") ||
                  (s.transitionOut?.type && s.transitionOut.type !== "none")
              ),
              hasAutoDucking: sequence.audioDucking.enabled,
              hasWatermark: branding.watermark.enabled,
            }}
            onClose={() => setExportOpen(false)}
            onPushToast={onPushToast}
          />
        </Suspense>
      )}

      {/* Right Responsive Adaptive Inspector (auto-compacts on <1440px when Media Bin is open) */}
      <div
        className={`flex min-h-0 shrink-0 transition-all ${
          isCompactViewport && leftDrawerTab !== "drawing" ? "max-w-52 overflow-hidden" : ""
        }`}
      >
      <EditorInspector
        pitchMode={scene.pitchMode}
        objects={scene.objects}
        selectedIds={selectedIds}
        gizmoActive={gizmoActive}
        autoKeyframe={autoKeyframe}
        onToggleGizmo={() => toggleGizmoMode(!gizmoActive)}
        onToggleAutoKeyframe={toggleAutoKeyframeMode}
        selectedStrip={
          selectedStripId
            ? sequence.strips.find((s) => s.id === selectedStripId) ?? null
            : null
        }
        audioDucking={sequence.audioDucking}
        effectDescriptors={effectDescriptors}
        playheadMsRef={playheadMsRef}
        onSequenceChange={setSequence}
        onSeekTimelineMs={(ms) => {
          void rpcBridge.invoke("playback.seek", { timeMs: ms }).catch(() => {});
        }}
        dimming={scene.dimming}
        turfKeying={scene.turfKeying}
        branding={branding}
        trackingProgress={trackingProgress}
        onSelectIds={(ids) => {
          onSetEditDomain("editor");
          setSelectedIds(ids);
        }}
        onToggleVisibility={(id, visible) =>
          void rpcBridge
            .invoke<{ scene?: FrameScenePayload }>(
              "telestration.toggleVisibility",
              { id, visible }
            )
            .then((res) => {
              if (res.scene) setScene(res.scene);
            })
        }
        onUpdateObjects={(ids, patch, coalesceKey) =>
          void handleUpdateObjects(ids, patch, coalesceKey)
        }
        onDuplicateObjects={(ids) => void handleDuplicate(ids)}
        onDeleteObjects={(ids) => void handleDelete(ids)}
        onUpdateDimming={(p) => void handleUpdateDimming(p)}
        onUpdateTurfKeying={(p) => void handleUpdateTurfKeying(p)}
        onStartTrack={(objectId) =>
          void rpcBridge
            .invoke("tracking.startClassicalTrack", { objectId })
            .then(() => setTrackingProgress({ objectId, progress: 0 }))
            .catch((err) =>
              onPushToast(
                err instanceof Error ? err.message : "Tracking failed",
                "error"
              )
            )
        }
        onCancelTrack={() =>
          void rpcBridge.invoke("tracking.cancelTrack").catch(() => {})
        }
        onStartReanchor={(objectId) => {
          setReanchoringObjectId(objectId);
          setActiveTool("select");
        }}
        onUpdateWatermark={(patch) =>
          void rpcBridge
            .invoke<BrandingStatePayload>("branding.setWatermark", patch)
            .then((br) => {
              if (br?.watermark) setBranding(br);
            })
        }
        onPickWatermarkImage={() =>
          void rpcBridge
            .invoke<BrandingStatePayload & { canceled?: boolean }>(
              "branding.pickWatermarkImageDialog"
            )
            .then((br) => {
              if (!br.canceled && br.watermark) setBranding(br);
            })
        }
        onUpsertLowerThird={(lt) =>
          void rpcBridge
            .invoke<BrandingStatePayload>("branding.upsertLowerThird", lt)
            .then((br) => {
              if (br?.lowerThirds) setBranding(br);
            })
        }
        onDeleteLowerThird={(id) =>
          void rpcBridge
            .invoke<BrandingStatePayload>("branding.deleteLowerThird", { id })
            .then((br) => {
              if (br?.lowerThirds) setBranding(br);
            })
        }
      />
      </div>
    </div>
  );
}
