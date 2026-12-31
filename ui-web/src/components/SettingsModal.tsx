import { useCallback, useEffect, useMemo, useState } from "react";
import {
  rpcBridge,
  type DiagnosticsPayload,
  type DisplayInfo,
  type ModelsStatusPayload,
  type QuickSystemTestResult,
  type StorageUsagePayload,
  type StudioSettings,
} from "../bridge/rpc";
import { SUPPORTED_LOCALES, useI18n } from "../i18n/useI18n";
import type { SettingsTabId, ToastKind } from "../stores/appStore";

interface SettingsModalProps {
  open: boolean;
  activeTab: SettingsTabId;
  onChangeTab: (tab: SettingsTabId) => void;
  onClose: () => void;
  settings: StudioSettings;
  hardwareTier: 0 | 1 | 2;
  gpuName: string;
  vramMb: number;
  ramMb: number;
  webview2Version: string;
  onSavePatch: (patch: Partial<StudioSettings>) => Promise<void>;
  onResetTab: (tab: SettingsTabId) => Promise<void>;
  onPushToast: (msg: string, kind?: ToastKind) => void;
}

const TABS: Array<{ id: SettingsTabId; labelKey: string; fallback: string }> = [
  { id: "appearance", labelKey: "settings_v2.tab_appearance", fallback: "Appearance" },
  { id: "language", labelKey: "settings_v2.tab_language", fallback: "Language" },
  { id: "hardware", labelKey: "settings_v2.tab_hardware", fallback: "Hardware" },
  { id: "tracking", labelKey: "settings_v2.tab_tracking", fallback: "Tracking" },
  { id: "shortcuts", labelKey: "settings_v2.tab_shortcuts", fallback: "Shortcuts" },
  { id: "storage", labelKey: "settings_v2.tab_storage", fallback: "Storage" },
  { id: "diagnostics", labelKey: "settings_v2.tab_diagnostics", fallback: "Diagnostics" },
];

const ACCENT_SWATCHES: Array<{
  id: StudioSettings["accent"];
  label: string;
  color: string;
}> = [
  { id: "indigo", label: "Indigo", color: "#5b4ce6" },
  { id: "orange", label: "Orange", color: "#f97316" },
  { id: "green", label: "Green", color: "#10b981" },
  { id: "red", label: "Red", color: "#ef4444" },
  { id: "blue", label: "Blue", color: "#3b82f6" },
];

const THEME_CARDS: Array<{
  id: StudioSettings["theme"];
  label: string;
  bg: string;
  surface: string;
  accent: string;
}> = [
  {
    id: "dark",
    label: "Sumi Graphite Dark",
    bg: "#0f1012",
    surface: "#1a1c21",
    accent: "#5b4ce6",
  },
  {
    id: "light",
    label: "Daylight Paper Light",
    bg: "#f7f7f5",
    surface: "#ffffff",
    accent: "#5b4ce6",
  },
  {
    id: "system",
    label: "System Auto",
    bg: "linear-gradient(135deg, #0f1012 50%, #f7f7f5 50%)",
    surface: "#2d3038",
    accent: "#f8b4cb",
  },
];

interface ShortcutDef {
  id: string;
  label: string;
  scope: "global" | "playback" | "editor" | "tagging";
  defaultKey: string;
}

const SHORTCUT_GROUPS: Array<{
  scope: ShortcutDef["scope"];
  title: string;
  items: ShortcutDef[];
}> = [
  {
    scope: "global",
    title: "Global & Studio",
    items: [
      { id: "command_palette", label: "Command Palette", scope: "global", defaultKey: "Ctrl+K" },
      { id: "save_project", label: "Save Project", scope: "global", defaultKey: "Ctrl+S" },
      { id: "undo", label: "Undo", scope: "global", defaultKey: "Ctrl+Z" },
      { id: "redo", label: "Redo", scope: "global", defaultKey: "Ctrl+Y" },
      { id: "dual_screen", label: "Dual-Screen Presenter", scope: "global", defaultKey: "F11" },
      { id: "studio_settings", label: "Studio Settings", scope: "global", defaultKey: "Ctrl+," },
    ],
  },
  {
    scope: "playback",
    title: "Playback",
    items: [
      { id: "play_pause", label: "Play / Pause", scope: "playback", defaultKey: "Space" },
      { id: "step_back", label: "Step Frame Back", scope: "playback", defaultKey: "Left" },
      { id: "step_forward", label: "Step Frame Forward", scope: "playback", defaultKey: "Right" },
      { id: "jump_back_5s", label: "Jump -5s", scope: "playback", defaultKey: "J" },
      { id: "jump_forward_5s", label: "Jump +5s", scope: "playback", defaultKey: "L" },
    ],
  },
  {
    scope: "editor",
    title: "Editor & Timeline",
    items: [
      { id: "select_tool", label: "Select Tool", scope: "editor", defaultKey: "V" },
      { id: "split_clip", label: "Split Clip", scope: "editor", defaultKey: "S" },
      { id: "stop_frame", label: "Insert Stop-Frame", scope: "editor", defaultKey: "H" },
      { id: "duplicate_object", label: "Duplicate Object", scope: "editor", defaultKey: "Ctrl+D" },
      { id: "delete_selected", label: "Delete Selected", scope: "editor", defaultKey: "Delete" },
    ],
  },
  {
    scope: "tagging",
    title: "Tagging Coding Board",
    items: [
      { id: "tag_buildup", label: "Buildup", scope: "tagging", defaultKey: "Q" },
      { id: "tag_progression", label: "Progression", scope: "tagging", defaultKey: "W" },
      { id: "tag_final_third", label: "Final Third", scope: "tagging", defaultKey: "E" },
      { id: "tag_key_play", label: "Key Play", scope: "tagging", defaultKey: "K" },
      { id: "tag_shot", label: "Shot", scope: "tagging", defaultKey: "S" },
      { id: "tag_atk_def", label: "Atk -> Def", scope: "tagging", defaultKey: "A" },
      { id: "tag_def_atk", label: "Def -> Atk", scope: "tagging", defaultKey: "D" },
      { id: "tag_high_press", label: "High Press", scope: "tagging", defaultKey: "1" },
      { id: "tag_mid_block", label: "Mid Block", scope: "tagging", defaultKey: "2" },
      { id: "tag_low_block", label: "Low Block", scope: "tagging", defaultKey: "3" },
      { id: "tag_corner", label: "Corner", scope: "tagging", defaultKey: "C" },
      { id: "tag_free_kick", label: "Free Kick", scope: "tagging", defaultKey: "F" },
    ],
  },
];

function formatBytesMb(bytes: number): string {
  const mb = bytes / (1024 * 1024);
  if (mb >= 1024) return `${(mb / 1024).toFixed(2)} GB`;
  return `${mb.toFixed(1)} MB`;
}

function formatKeyEvent(e: KeyboardEvent): string | null {
  if (["Control", "Shift", "Alt", "Meta"].includes(e.key)) return null;
  const parts: string[] = [];
  if (e.ctrlKey) parts.push("Ctrl");
  if (e.altKey) parts.push("Alt");
  if (e.shiftKey && e.key.length > 1) parts.push("Shift");
  let key = e.key;
  if (key === " ") key = "Space";
  else if (key === "ArrowLeft") key = "Left";
  else if (key === "ArrowRight") key = "Right";
  else if (key === "ArrowUp") key = "Up";
  else if (key === "ArrowDown") key = "Down";
  else if (key.length === 1) key = key.toUpperCase();
  parts.push(key);
  return parts.join("+");
}

export default function SettingsModal({
  open,
  activeTab,
  onChangeTab,
  onClose,
  settings,
  hardwareTier,
  gpuName,
  vramMb,
  ramMb,
  webview2Version,
  onSavePatch,
  onResetTab,
  onPushToast,
}: SettingsModalProps) {
  const { t } = useI18n();
  const [hwAdvancedOpen, setHwAdvancedOpen] = useState(false);
  const [displays, setDisplays] = useState<DisplayInfo[]>([]);
  const [diag, setDiag] = useState<DiagnosticsPayload | null>(null);
  const [quickTest, setQuickTest] = useState<QuickSystemTestResult | null>(null);
  const [modelsStatus, setModelsStatus] = useState<ModelsStatusPayload | null>(null);
  const [storageUsage, setStorageUsage] = useState<StorageUsagePayload | null>(null);
  const [shortcutFilter, setShortcutFilter] = useState("");
  const [capturingId, setCapturingId] = useState<string | null>(null);
  const [conflictWarn, setConflictWarn] = useState<string | null>(null);

  const refreshModels = useCallback(async () => {
    try {
      const res = await rpcBridge.invoke<ModelsStatusPayload>("settings.getModelsStatus");
      setModelsStatus(res);
    } catch {
      // Ignore
    }
  }, []);

  const refreshStorage = useCallback(async () => {
    try {
      const res = await rpcBridge.invoke<StorageUsagePayload>("settings.getStorageUsage");
      setStorageUsage(res);
    } catch {
      // Ignore
    }
  }, []);

  useEffect(() => {
    if (!open) return;
    if (activeTab === "hardware") {
      void rpcBridge
        .invoke<{ displays: DisplayInfo[] }>("settings.listDisplays")
        .then((res) => setDisplays(res.displays ?? []))
        .catch(() => {});
    }
    if (activeTab === "tracking") {
      void refreshModels();
    }
    if (activeTab === "storage") {
      void refreshStorage();
    }
    if (activeTab === "diagnostics") {
      void rpcBridge
        .invoke<DiagnosticsPayload>("system.getDiagnostics")
        .then((res) => setDiag(res))
        .catch(() => {});
    }
  }, [open, activeTab, refreshModels, refreshStorage]);

  // Esc closes modal unless actively capturing a shortcut key
  useEffect(() => {
    if (!open) return;
    const onKeyDown = (e: KeyboardEvent) => {
      if (capturingId) {
        e.preventDefault();
        e.stopPropagation();
        if (e.key === "Escape") {
          setCapturingId(null);
          setConflictWarn(null);
          return;
        }
        const combo = formatKeyEvent(e);
        if (!combo) return;

        // Check duplicate within same scope
        const group = SHORTCUT_GROUPS.find((g) =>
          g.items.some((it) => it.id === capturingId)
        );
        const dup = group?.items.find((it) => {
          if (it.id === capturingId) return false;
          const cur = settings.bindings[it.id] ?? it.defaultKey;
          return cur.toLowerCase() === combo.toLowerCase();
        });
        if (dup) {
          setConflictWarn(`"${combo}" is already assigned to "${dup.label}" in ${group?.title}.`);
        } else {
          setConflictWarn(null);
        }

        const nextBindings = { ...settings.bindings, [capturingId]: combo };
        setCapturingId(null);
        void onSavePatch({ bindings: nextBindings });
        return;
      }

      if (e.key === "Escape") {
        e.preventDefault();
        onClose();
      }
    };
    window.addEventListener("keydown", onKeyDown, true);
    return () => window.removeEventListener("keydown", onKeyDown, true);
  }, [open, capturingId, settings.bindings, onSavePatch, onClose]);

  const filteredShortcutGroups = useMemo(() => {
    const q = shortcutFilter.trim().toLowerCase();
    if (!q) return SHORTCUT_GROUPS;
    return SHORTCUT_GROUPS.map((g) => ({
      ...g,
      items: g.items.filter(
        (it) =>
          it.label.toLowerCase().includes(q) ||
          (settings.bindings[it.id] ?? it.defaultKey).toLowerCase().includes(q)
      ),
    })).filter((g) => g.items.length > 0);
  }, [shortcutFilter, settings.bindings]);

  if (!open) return null;

  const handleClearCache = async () => {
    try {
      const res = await rpcBridge.invoke<{ freedBytes: number }>("settings.clearCache");
      const mb = (res.freedBytes / (1024 * 1024)).toFixed(1);
      onPushToast(`Cleared ${mb} MB`, "success");
      await refreshStorage();
    } catch {
      onPushToast("Failed to clear cache", "error");
    }
  };

  const handleImportModel = async (modelId: string) => {
    try {
      const res = await rpcBridge.invoke<ModelsStatusPayload>(
        "settings.importOnnxModelDialog",
        { modelId }
      );
      setModelsStatus(res);
      if (!res.canceled) {
        onPushToast("ONNX model imported successfully", "success");
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to import ONNX model",
        "error"
      );
    }
  };

  const handleUnloadModels = async () => {
    try {
      await rpcBridge.invoke("settings.unloadAiModels");
      onPushToast("AI models unloaded from VRAM", "success");
      await refreshModels();
    } catch {
      onPushToast("Failed to unload AI models", "error");
    }
  };

  const handleResetTour = async () => {
    try {
      const saved = await rpcBridge.invoke<StudioSettings>("settings.resetGuidedTour");
      await onSavePatch({ guided_tour: saved.guided_tour });
      onPushToast("Guided tour reset and re-enabled", "success");
    } catch {
      onPushToast("Failed to reset guided tour", "error");
    }
  };

  const handleQuickTest = async () => {
    try {
      const res = await rpcBridge.invoke<QuickSystemTestResult>("system.runQuickSystemTest");
      setQuickTest(res);
      onPushToast(
        res.passed ? "Quick System Test: PASS" : "Quick System Test found issues",
        res.passed ? "success" : "warning"
      );
    } catch {
      onPushToast("Quick System Test failed", "error");
    }
  };

  const handleCopyDiag = async () => {
    const text = JSON.stringify(
      {
        appVersion: "1.5.0",
        hardwareTier,
        gpuName,
        vramMb,
        ramMb,
        webview2Version,
        diagnostics: diag,
      },
      null,
      2
    );
    try {
      await navigator.clipboard.writeText(text);
      onPushToast("System info copied to clipboard", "success");
    } catch {
      onPushToast("Clipboard write unavailable", "warning");
    }
  };

  const ringBufferEstRamMb = Math.round(settings.ring_buffer_frames * 9.5);
  const cacheUsedPct = storageUsage
    ? Math.min(100, (storageUsage.totalBytes / Math.max(1, storageUsage.limitBytes)) * 100)
    : 0;

  return (
    <div
      className="fixed inset-0 z-50 flex items-center justify-center p-4"
      style={{ backgroundColor: "var(--rl-bg-scrim)" }}
      onMouseDown={(e) => {
        if (e.target === e.currentTarget) onClose();
      }}
    >
      <div
        className="rl-surface flex h-[min(680px,90vh)] w-[min(920px,95vw)] overflow-hidden rounded-2xl border shadow-2xl"
        role="dialog"
        aria-label="Studio Settings"
      >
        {/* Left Navigation Sidebar */}
        <aside
          className="flex w-48 shrink-0 flex-col border-r p-3"
          style={{
            backgroundColor: "var(--rl-bg-canvas)",
            borderColor: "var(--rl-border-subtle)",
          }}
        >
          <div className="mb-3 px-2 text-sm font-bold">
            {t("settings.title") || "Studio Settings"}
          </div>
          <nav className="flex flex-1 flex-col gap-1 overflow-y-auto">
            {TABS.map((tab) => {
              const active = tab.id === activeTab;
              return (
                <button
                  key={tab.id}
                  type="button"
                  onClick={() => onChangeTab(tab.id)}
                  className="cursor-pointer rounded-lg px-2.5 py-2 text-left text-xs font-semibold transition-colors"
                  style={{
                    backgroundColor: active ? "var(--rl-accent-soft)" : "transparent",
                    color: active ? "var(--rl-text-primary)" : "var(--rl-text-secondary)",
                  }}
                >
                  {t(tab.labelKey) || tab.fallback}
                </button>
              );
            })}
          </nav>
        </aside>

        {/* Right Scrollable Content + Unified Footer */}
        <section className="flex min-w-0 flex-1 flex-col">
          <div
            className="flex shrink-0 items-center justify-between border-b px-5 py-3"
            style={{ borderColor: "var(--rl-border-subtle)" }}
          >
            <h2 className="text-sm font-bold capitalize">
              {TABS.find((tb) => tb.id === activeTab)?.fallback ?? activeTab}
            </h2>
            <span className="font-mono text-xs opacity-60">v1.5.0</span>
          </div>

          <div className="flex-1 space-y-4 overflow-y-auto p-5 text-xs">
            {/* TAB 1: APPEARANCE */}
            {activeTab === "appearance" && (
              <>
                <SettingsCard title="Theme & Accent">
                  <div className="grid grid-cols-1 gap-2.5 sm:grid-cols-3">
                    {THEME_CARDS.map((tc) => {
                      const active = settings.theme === tc.id;
                      return (
                        <button
                          key={tc.id}
                          type="button"
                          onClick={() => void onSavePatch({ theme: tc.id })}
                          className={`flex cursor-pointer flex-col gap-2 rounded-xl border p-2.5 text-left transition-all ${
                            active ? "ring-2 ring-(--rl-accent)" : ""
                          }`}
                          style={{
                            borderColor: active
                              ? "var(--rl-accent)"
                              : "var(--rl-border-subtle)",
                            backgroundColor: "var(--rl-bg-surface)",
                          }}
                        >
                          <div
                            className="flex h-10 w-full items-end rounded-lg border p-1.5"
                            style={{
                              background: tc.bg,
                              borderColor: "var(--rl-border-subtle)",
                            }}
                          >
                            <span
                              className="h-2.5 w-8 rounded-sm"
                              style={{ backgroundColor: tc.accent }}
                            />
                          </div>
                          <span className="text-xs font-semibold">{tc.label}</span>
                        </button>
                      );
                    })}
                  </div>

                  <div className="pt-2">
                    <div className="mb-2 font-medium opacity-80">Accent Color</div>
                    <div className="flex flex-wrap gap-2">
                      {ACCENT_SWATCHES.map((sw) => {
                        const active = settings.accent === sw.id;
                        return (
                          <button
                            key={sw.id}
                            type="button"
                            onClick={() => void onSavePatch({ accent: sw.id })}
                            className={`rl-btn flex items-center gap-2 ${
                              active ? "rl-btn-primary" : ""
                            }`}
                          >
                            <span
                              className="inline-block h-3 w-3 rounded-full border border-white/40"
                              style={{ backgroundColor: sw.color }}
                            />
                            <span>{sw.label}</span>
                          </button>
                        );
                      })}
                    </div>
                  </div>
                </SettingsCard>

                <SettingsCard title="Density & UI Scale">
                  <SettingRow
                    label="Layout Density"
                    hint="Comfortable recommended for spacious workspaces"
                  >
                    <div className="flex gap-1.5">
                      {(["comfortable", "compact"] as const).map((d) => (
                        <button
                          key={d}
                          type="button"
                          onClick={() => void onSavePatch({ density: d })}
                          className={`rl-btn capitalize ${
                            settings.density === d ? "rl-btn-primary" : ""
                          }`}
                        >
                          {d}
                        </button>
                      ))}
                    </div>
                  </SettingRow>

                  <SettingRow label={`UI Scale (${Math.round(settings.ui_scale * 100)}%)`}>
                    <div className="flex items-center gap-2">
                      <input
                        type="range"
                        min={0.8}
                        max={1.5}
                        step={0.05}
                        value={settings.ui_scale}
                        onChange={(e) =>
                          void onSavePatch({ ui_scale: Number(e.target.value) })
                        }
                        className="h-1.5 w-40 accent-(--rl-accent)"
                      />
                      <button
                        type="button"
                        className="rl-btn px-2 py-0.5 font-mono text-xs"
                        onClick={() => void onSavePatch({ ui_scale: 1.0 })}
                      >
                        100%
                      </button>
                    </div>
                  </SettingRow>
                </SettingsCard>

                <SettingsCard title="Studio Behavior & 2015 PC Effects">
                  <SettingRow label="Visual Effects">
                    <select
                      className="rl-btn"
                      value={settings.reduced_effects_mode}
                      onChange={(e) =>
                        void onSavePatch({
                          reduced_effects_mode: e.target
                            .value as StudioSettings["reduced_effects_mode"],
                        })
                      }
                    >
                      <option value="auto">Auto by Hardware Tier</option>
                      <option value="on">Reduced Effects - Solid Surfaces (2015 PC)</option>
                      <option value="off">Full Frosted Glass</option>
                    </select>
                  </SettingRow>

                  <SettingRow label="Auto-Hide Transport Bar During Playback">
                    <input
                      type="checkbox"
                      checked={settings.auto_hide_transport}
                      onChange={(e) =>
                        void onSavePatch({ auto_hide_transport: e.target.checked })
                      }
                      className="h-4 w-4 accent-(--rl-accent)"
                    />
                  </SettingRow>

                  <SettingRow label="Show Start Screen on Startup">
                    <input
                      type="checkbox"
                      checked={settings.show_start_screen}
                      onChange={(e) =>
                        void onSavePatch({ show_start_screen: e.target.checked })
                      }
                      className="h-4 w-4 accent-(--rl-accent)"
                    />
                  </SettingRow>

                  <SettingRow
                    label="Interactive Onboarding"
                    hint="Re-enable the 5-step Studio Guided Tour"
                  >
                    <button
                      type="button"
                      className="rl-btn"
                      onClick={() => void handleResetTour()}
                    >
                      Reset Guided Tour
                    </button>
                  </SettingRow>
                </SettingsCard>

                <SettingsCard title="Editor & Audio Defaults">
                  <SettingRow label="Default Stop-Frame Duration (0.5s - 60s)">
                    <div className="flex items-center gap-1.5">
                      <input
                        type="number"
                        min={0.5}
                        max={60}
                        step={0.5}
                        value={settings.default_stop_frame_sec}
                        onChange={(e) => {
                          const v = parseFloat(e.target.value);
                          if (Number.isFinite(v)) {
                            void onSavePatch({
                              default_stop_frame_sec: Math.max(0.5, Math.min(60, v)),
                            });
                          }
                        }}
                        className="rl-btn w-20 text-right font-mono"
                      />
                      <span className="font-mono opacity-70">s</span>
                    </div>
                  </SettingRow>

                  <SettingRow label="Enable Voice-Over Auto-Ducking by Default">
                    <input
                      type="checkbox"
                      checked={settings.default_auto_ducking}
                      onChange={(e) =>
                        void onSavePatch({ default_auto_ducking: e.target.checked })
                      }
                      className="h-4 w-4 accent-(--rl-accent)"
                    />
                  </SettingRow>

                  <SettingRow label={`Default Ducking Depth (${settings.default_duck_db} dB)`}>
                    <input
                      type="range"
                      min={-24}
                      max={-3}
                      step={1}
                      value={settings.default_duck_db}
                      onChange={(e) =>
                        void onSavePatch({ default_duck_db: Number(e.target.value) })
                      }
                      className="h-1.5 w-40 accent-(--rl-accent)"
                    />
                  </SettingRow>
                </SettingsCard>
              </>
            )}

            {/* TAB 2: LANGUAGE */}
            {activeTab === "language" && (
              <>
                <SettingsCard title="Interface & Report Localization">
                  <SettingRow label="UI Language (13 Locales)">
                    <select
                      className="rl-btn"
                      value={settings.ui_language}
                      onChange={(e) =>
                        void onSavePatch({ ui_language: e.target.value })
                      }
                    >
                      {SUPPORTED_LOCALES.map((loc) => (
                        <option key={loc.code} value={loc.code}>
                          {loc.label}
                        </option>
                      ))}
                    </select>
                  </SettingRow>

                  <SettingRow
                    label="Default Report Language (13 Locales)"
                    hint="Used for PDF Report Studio cover and section labels independently from the UI language"
                  >
                    <select
                      className="rl-btn"
                      value={settings.report_language}
                      onChange={(e) =>
                        void onSavePatch({ report_language: e.target.value })
                      }
                    >
                      {SUPPORTED_LOCALES.map((loc) => (
                        <option key={loc.code} value={loc.code}>
                          {loc.label}
                        </option>
                      ))}
                    </select>
                  </SettingRow>
                </SettingsCard>

                <SettingsCard title="Regional Units">
                  <SettingRow label="Measurement Units">
                    <select
                      className="rl-btn"
                      value={settings.unit_system}
                      onChange={(e) =>
                        void onSavePatch({
                          unit_system: e.target.value as "metric" | "imperial",
                        })
                      }
                    >
                      <option value="metric">Metric (m, km/h)</option>
                      <option value="imperial">Imperial (yd, mph)</option>
                    </select>
                  </SettingRow>
                </SettingsCard>
              </>
            )}

            {/* TAB 3: HARDWARE */}
            {activeTab === "hardware" && (
              <>
                <SettingsCard title="Detected Hardware Summary">
                  <div className="flex flex-wrap items-center justify-between gap-2">
                    <div className="flex items-center gap-2">
                      <span
                        className="rounded-full px-2.5 py-0.5 font-mono text-xs font-bold text-white"
                        style={{ backgroundColor: "var(--rl-accent)" }}
                      >
                        Tier {hardwareTier}
                      </span>
                      <span className="font-semibold">{gpuName}</span>
                    </div>
                    <span className="font-mono opacity-75">
                      {vramMb} MB VRAM / {ramMb} MB RAM
                    </span>
                  </div>
                  <p className="opacity-75">
                    {hardwareTier === 0
                      ? "2015 PC Safe Mode active: opaque surfaces, software decode, OpenH264 CPU encode, and Child-HWND OpenGL fallback."
                      : "Hardware decode/encode pipeline and DirectComposition zero-copy viewport are active."}
                  </p>
                </SettingsCard>

                <SettingsCard title="Display & Viewport">
                  <SettingRow label="Dual-Screen Presenter Display">
                    <div className="flex items-center gap-2">
                      <select
                        className="rl-btn"
                        value={settings.dual_screen_monitor_index}
                        onChange={(e) =>
                          void onSavePatch({
                            dual_screen_monitor_index: Number(e.target.value),
                          })
                        }
                      >
                        {displays.length === 0 ? (
                          <option value={0}>Primary Display</option>
                        ) : (
                          displays.map((d) => (
                            <option key={d.index} value={d.index}>
                              {d.name}
                            </option>
                          ))
                        )}
                      </select>
                      <button
                        type="button"
                        className="rl-btn"
                        onClick={() =>
                          void rpcBridge.invoke("settings.testPresenterWindow")
                        }
                      >
                        Test Window
                      </button>
                    </div>
                  </SettingRow>

                  <SettingRow
                    label="Viewport Composition Mode"
                    hint="Changing composition mode takes effect on next restart"
                  >
                    <select
                      className="rl-btn"
                      value={settings.viewport_mode}
                      onChange={(e) =>
                        void onSavePatch({
                          viewport_mode: e.target
                            .value as StudioSettings["viewport_mode"],
                        })
                      }
                    >
                      <option value="auto">Auto DirectComposition</option>
                      <option value="child_hwnd">
                        Child-HWND OpenGL 3.3 (2015 PC Fallback)
                      </option>
                    </select>
                  </SettingRow>
                </SettingsCard>

                <div
                  className="rounded-xl border"
                  style={{
                    backgroundColor: "var(--rl-bg-elevated)",
                    borderColor: "var(--rl-border-subtle)",
                  }}
                >
                  <button
                    type="button"
                    onClick={() => setHwAdvancedOpen((o) => !o)}
                    className="flex w-full cursor-pointer items-center justify-between px-4 py-3 font-semibold"
                  >
                    <span>Advanced Hardware Overrides</span>
                    <span className="opacity-70">{hwAdvancedOpen ? "Hide" : "Show"}</span>
                  </button>
                  {hwAdvancedOpen && (
                    <div
                      className="space-y-3 border-t p-4"
                      style={{ borderColor: "var(--rl-border-subtle)" }}
                    >
                      <SettingRow label="Hardware Tier Override">
                        <select
                          className="rl-btn"
                          value={settings.tier_override}
                          onChange={(e) =>
                            void onSavePatch({ tier_override: e.target.value })
                          }
                        >
                          <option value="auto">Auto</option>
                          <option value="tier0">Tier 0 (CPU / 2015 PC)</option>
                          <option value="tier1">Tier 1 (Universal)</option>
                          <option value="tier2">Tier 2 (Modern GPU)</option>
                        </select>
                      </SettingRow>
                      <SettingRow label="Decode Backend">
                        <select
                          className="rl-btn"
                          value={settings.decode_backend}
                          onChange={(e) =>
                            void onSavePatch({ decode_backend: e.target.value })
                          }
                        >
                          <option value="auto">Auto (D3D11VA)</option>
                          <option value="d3d11va">D3D11VA</option>
                          <option value="dxva2">DXVA2</option>
                          <option value="sw">Software CPU</option>
                        </select>
                      </SettingRow>
                      <SettingRow label="Encode Backend">
                        <select
                          className="rl-btn"
                          value={settings.encode_backend}
                          onChange={(e) =>
                            void onSavePatch({ encode_backend: e.target.value })
                          }
                        >
                          <option value="auto">Auto</option>
                          <option value="nvenc">NVENC</option>
                          <option value="amf">AMD AMF</option>
                          <option value="qsv">Intel QSV</option>
                          <option value="libx264">OpenH264 CPU</option>
                        </select>
                      </SettingRow>
                      <SettingRow
                        label={`Frame Ring Buffer (${settings.ring_buffer_frames} frames)`}
                        hint={`Estimated RAM: ~${ringBufferEstRamMb} MB`}
                      >
                        <input
                          type="range"
                          min={16}
                          max={24}
                          step={1}
                          value={settings.ring_buffer_frames}
                          onChange={(e) =>
                            void onSavePatch({
                              ring_buffer_frames: Number(e.target.value),
                            })
                          }
                          className="h-1.5 w-40 accent-(--rl-accent)"
                        />
                      </SettingRow>
                    </div>
                  )}
                </div>
              </>
            )}

            {/* TAB 4: TRACKING */}
            {activeTab === "tracking" && (
              <>
                <SettingsCard title="Tracking & Pitch Defaults">
                  <SettingRow label="Default Tracker">
                    <select
                      className="rl-btn"
                      value={settings.default_tracker_algo}
                      onChange={(e) =>
                        void onSavePatch({ default_tracker_algo: e.target.value })
                      }
                    >
                      <option value="classical_kcf">Classical OpenCV KCF (0 VRAM)</option>
                      <option value="classical_csrt">Classical OpenCV CSRT (0 VRAM)</option>
                      <option value="directml_onnx">ONNX DirectML + ByteTrack</option>
                    </select>
                  </SettingRow>

                  <SettingRow label="Default Pitch Blueprint">
                    <select
                      className="rl-btn"
                      value={settings.default_pitch_blueprint}
                      onChange={(e) =>
                        void onSavePatch({ default_pitch_blueprint: e.target.value })
                      }
                    >
                      <option value="fifa_105x68">FIFA Standard (105m x 68m)</option>
                      <option value="futsal_40x20">Futsal (40m x 20m)</option>
                    </select>
                  </SettingRow>

                  <SettingRow label="Enable Turf Keying By Default">
                    <input
                      type="checkbox"
                      checked={settings.default_turf_keying}
                      onChange={(e) =>
                        void onSavePatch({ default_turf_keying: e.target.checked })
                      }
                      className="h-4 w-4 accent-(--rl-accent)"
                    />
                  </SettingRow>
                </SettingsCard>

                <SettingsCard title="Optional ONNX AI Models">
                  <div className="grid grid-cols-1 gap-3 sm:grid-cols-2">
                    {[
                      {
                        id: "yolo_player_ball",
                        title: "Player & Ball AI Tracker",
                        pathLabel: "models/yolo11n_football.onnx",
                      },
                      {
                        id: "pitch_keypoints",
                        title: "Pitch Line Keypoint AI",
                        pathLabel: "models/pitch_keypoints_lite.onnx",
                      },
                    ].map((card) => {
                      const st = modelsStatus?.models.find((m) => m.id === card.id);
                      const installed = Boolean(st?.installed);
                      return (
                        <div
                          key={card.id}
                          className="flex flex-col justify-between gap-2.5 rounded-xl border p-3"
                          style={{
                            backgroundColor: "var(--rl-bg-surface)",
                            borderColor: "var(--rl-border-subtle)",
                          }}
                        >
                          <div>
                            <div className="font-semibold">{card.title}</div>
                            <div className="mt-0.5 font-mono text-xs opacity-65">
                              {card.pathLabel}
                            </div>
                          </div>
                          <div className="flex flex-wrap items-center justify-between gap-2">
                            <span
                              className="rounded-full px-2 py-0.5 font-mono text-xs font-semibold"
                              style={{
                                backgroundColor: installed
                                  ? "rgba(16, 185, 129, 0.16)"
                                  : "var(--rl-bg-elevated)",
                                color: installed
                                  ? "#34d399"
                                  : "var(--rl-text-muted)",
                              }}
                            >
                              {installed
                                ? `Ready (${formatBytesMb(st?.sizeBytes ?? 0)})`
                                : "Not Installed (Optional)"}
                            </span>
                            <button
                              type="button"
                              className="rl-btn px-2.5 py-1 text-xs"
                              onClick={() => void handleImportModel(card.id)}
                            >
                              Import Local .onnx...
                            </button>
                          </div>
                        </div>
                      );
                    })}
                  </div>

                  <div className="flex flex-wrap items-center justify-between gap-2 pt-2">
                    <div className="flex items-center gap-2">
                      <span className="font-medium">Execution Provider</span>
                      <select
                        className="rl-btn"
                        value={settings.onnx_execution_provider}
                        onChange={(e) =>
                          void onSavePatch({ onnx_execution_provider: e.target.value })
                        }
                      >
                        <option value="auto_dml">Auto DirectML -&gt; CPU</option>
                        <option value="cpu_only">CPU Only</option>
                      </select>
                    </div>
                    <div className="flex flex-wrap gap-2">
                      <button
                        type="button"
                        className="rl-btn"
                        onClick={() => void rpcBridge.invoke("settings.openModelsFolder")}
                      >
                        Open Models Folder
                      </button>
                      <button
                        type="button"
                        className="rl-btn"
                        onClick={() => void handleUnloadModels()}
                      >
                        Unload AI Models
                      </button>
                    </div>
                  </div>
                </SettingsCard>
              </>
            )}

            {/* TAB 5: SHORTCUTS */}
            {activeTab === "shortcuts" && (
              <>
                <div className="flex flex-wrap items-center justify-between gap-2">
                  <input
                    type="search"
                    value={shortcutFilter}
                    onChange={(e) => setShortcutFilter(e.target.value)}
                    placeholder="Filter shortcuts by action or key..."
                    className="rl-btn w-full sm:w-72"
                  />
                  {conflictWarn && (
                    <span className="font-medium text-amber-400">{conflictWarn}</span>
                  )}
                </div>

                {filteredShortcutGroups.map((group) => (
                  <SettingsCard key={group.scope} title={group.title}>
                    <div className="divide-y divide-white/5">
                      {group.items.map((item) => {
                        const isCapturing = capturingId === item.id;
                        const currentKey =
                          settings.bindings[item.id] ?? item.defaultKey;
                        return (
                          <div
                            key={item.id}
                            className="flex items-center justify-between gap-3 py-1.5"
                          >
                            <span className="font-medium">{item.label}</span>
                            <button
                              type="button"
                              onClick={() => {
                                setCapturingId(isCapturing ? null : item.id);
                                setConflictWarn(null);
                              }}
                              className={`cursor-pointer rounded-md border px-2.5 py-1 font-mono text-xs transition-colors ${
                                isCapturing
                                  ? "border-(--rl-accent) bg-(--rl-accent) text-white"
                                  : ""
                              }`}
                              style={
                                isCapturing
                                  ? undefined
                                  : {
                                      backgroundColor: "var(--rl-bg-surface)",
                                      borderColor: "var(--rl-border-subtle)",
                                    }
                              }
                            >
                              {isCapturing ? "Press key... (Esc cancels)" : currentKey}
                            </button>
                          </div>
                        );
                      })}
                    </div>
                  </SettingsCard>
                ))}
              </>
            )}

            {/* TAB 6: STORAGE */}
            {activeTab === "storage" && (
              <>
                <SettingsCard title="Disk Cache Usage">
                  <div className="space-y-2">
                    <div className="flex items-center justify-between font-mono">
                      <span>
                        {storageUsage
                          ? `${formatBytesMb(storageUsage.totalBytes)} / ${settings.max_cache_gb.toFixed(1)} GB used`
                          : "Scanning cache..."}
                      </span>
                      <span>{cacheUsedPct.toFixed(1)}%</span>
                    </div>
                    <div
                      className="h-2 w-full overflow-hidden rounded-full"
                      style={{ backgroundColor: "var(--rl-bg-surface)" }}
                    >
                      <div
                        className="h-full rounded-full transition-all"
                        style={{
                          width: `${Math.max(2, cacheUsedPct)}%`,
                          backgroundColor: "var(--rl-accent)",
                        }}
                      />
                    </div>
                    <div className="flex flex-wrap gap-2 pt-1 font-mono text-xs opacity-80">
                      <span
                        className="rounded-md px-2 py-0.5"
                        style={{ backgroundColor: "var(--rl-bg-surface)" }}
                      >
                        Proxies: {formatBytesMb(storageUsage?.proxiesBytes ?? 0)}
                      </span>
                      <span
                        className="rounded-md px-2 py-0.5"
                        style={{ backgroundColor: "var(--rl-bg-surface)" }}
                      >
                        Thumbnails: {formatBytesMb(storageUsage?.thumbsBytes ?? 0)}
                      </span>
                      <span
                        className="rounded-md px-2 py-0.5"
                        style={{ backgroundColor: "var(--rl-bg-surface)" }}
                      >
                        Waveforms: {formatBytesMb(storageUsage?.waveformsBytes ?? 0)}
                      </span>
                    </div>
                  </div>

                  <SettingRow label="Auto-Proxy Policy">
                    <select
                      className="rl-btn"
                      value={settings.auto_proxy_policy}
                      onChange={(e) =>
                        void onSavePatch({ auto_proxy_policy: e.target.value })
                      }
                    >
                      <option value="never">Never</option>
                      <option value="gt_1080p_or_hevc">
                        Automatic (&gt;1080p or HEVC)
                      </option>
                      <option value="always">Always</option>
                    </select>
                  </SettingRow>

                  <SettingRow label={`Cache Limit (${settings.max_cache_gb} GB)`}>
                    <input
                      type="range"
                      min={1}
                      max={50}
                      step={1}
                      value={settings.max_cache_gb}
                      onChange={(e) =>
                        void onSavePatch({ max_cache_gb: Number(e.target.value) })
                      }
                      className="h-1.5 w-40 accent-(--rl-accent)"
                    />
                  </SettingRow>

                  <SettingRow label="Inactive Cache Cleanup">
                    <button
                      type="button"
                      className="rl-btn"
                      onClick={() => void handleClearCache()}
                    >
                      Clear Cache Now
                    </button>
                  </SettingRow>
                </SettingsCard>

                <SettingsCard title="Auto-Save">
                  <SettingRow label="Project Auto-Save Interval">
                    <select
                      className="rl-btn"
                      value={settings.auto_save_interval_min}
                      onChange={(e) =>
                        void onSavePatch({
                          auto_save_interval_min: Number(e.target.value),
                        })
                      }
                    >
                      <option value={0}>Off</option>
                      <option value={1}>1 min</option>
                      <option value={3}>3 min</option>
                      <option value={5}>5 min</option>
                      <option value={10}>10 min</option>
                    </select>
                  </SettingRow>
                </SettingsCard>

                <SettingsCard title="Portable Workspace Folders">
                  <div className="mb-2 flex items-center gap-2">
                    <span className="opacity-75">Active Storage Mode:</span>
                    <span
                      className="rounded-full px-2.5 py-0.5 font-mono text-xs font-semibold text-white"
                      style={{ backgroundColor: "var(--rl-accent)" }}
                    >
                      {storageUsage?.storageMode ?? "Portable"}
                    </span>
                  </div>
                  <div className="space-y-2">
                    {(
                      [
                        { kind: "projects", label: "Projects", path: storageUsage?.projectsDir },
                        { kind: "cache", label: "Cache", path: storageUsage?.cacheDir },
                        { kind: "models", label: "Models", path: storageUsage?.modelsDir },
                        { kind: "logs", label: "Logs", path: storageUsage?.logsDir },
                      ] as const
                    ).map((row) => (
                      <div
                        key={row.kind}
                        className="flex items-center justify-between gap-2 rounded-lg border px-3 py-1.5"
                        style={{
                          backgroundColor: "var(--rl-bg-surface)",
                          borderColor: "var(--rl-border-subtle)",
                        }}
                      >
                        <div className="min-w-0 flex-1">
                          <div className="font-semibold">{row.label}</div>
                          <div className="truncate font-mono text-xs opacity-65">
                            {row.path ?? "..."}
                          </div>
                        </div>
                        <button
                          type="button"
                          className="rl-btn shrink-0 px-2.5 py-1 text-xs"
                          onClick={() =>
                            void rpcBridge.invoke("settings.openFolder", {
                              kind: row.kind,
                            })
                          }
                        >
                          Open
                        </button>
                      </div>
                    ))}
                  </div>
                </SettingsCard>
              </>
            )}

            {/* TAB 7: DIAGNOSTICS */}
            {activeTab === "diagnostics" && (
              <>
                <div className="grid grid-cols-1 gap-2.5 sm:grid-cols-2">
                  <KpiCard
                    label="Live Viewport"
                    value={
                      diag
                        ? `${diag.fps.toFixed(1)} FPS (${diag.frameTimeMs.toFixed(1)} ms)`
                        : "Loading..."
                    }
                  />
                  <KpiCard
                    label="Viewport Composition Mode"
                    value={diag ? diag.viewportMode : "direct_composition"}
                  />
                  <KpiCard
                    label="GPU / VRAM"
                    value={diag ? `${diag.gpuName} (${diag.vramMb} MB)` : gpuName}
                  />
                  <KpiCard
                    label="Process RSS / System RAM"
                    value={
                      diag
                        ? `${diag.processRssMb.toFixed(1)} MB / ${diag.totalRamMb} MB`
                        : `${ramMb} MB`
                    }
                  />
                  <KpiCard
                    label="Decode / Encode Backend"
                    value={
                      diag ? `${diag.decodeBackend} / ${diag.encodeBackend}` : "auto"
                    }
                  />
                  <KpiCard
                    label="Storage Mode"
                    value={diag ? diag.storageMode : "Portable"}
                  />
                  <KpiCard
                    label="Optional AI Models (ONNX)"
                    value={
                      diag
                        ? `${
                            Object.values(diag.onnxModels).filter(Boolean).length
                          }/2 Installed (${diag.onnxProvider ?? "Auto DirectML -> CPU"})`
                        : "0/2 Installed"
                    }
                  />
                  <KpiCard
                    label="WebView2 Runtime"
                    value={webview2Version || "Evergreen"}
                  />
                </div>

                <div className="flex flex-wrap gap-2 pt-1">
                  <button
                    type="button"
                    className="rl-btn rl-btn-primary"
                    onClick={() => void handleQuickTest()}
                  >
                    Run Quick System Test
                  </button>
                  <button
                    type="button"
                    className="rl-btn"
                    onClick={() => void handleCopyDiag()}
                  >
                    Copy System Info
                  </button>
                  <button
                    type="button"
                    className="rl-btn"
                    onClick={() => void rpcBridge.invoke("system.openLogsFolder")}
                  >
                    Open Logs Folder
                  </button>
                  <button
                    type="button"
                    className="rl-btn"
                    onClick={() => void rpcBridge.invoke("system.openDataFolder")}
                  >
                    Open Data Folder
                  </button>
                </div>

                {quickTest && (
                  <div
                    className="space-y-1.5 rounded-xl border p-3.5"
                    style={{
                      backgroundColor: "var(--rl-bg-elevated)",
                      borderColor: "var(--rl-border-subtle)",
                    }}
                  >
                    <div className="mb-1 flex items-center justify-between font-semibold">
                      <span>Quick System Test Results</span>
                      <span
                        className="font-mono text-xs"
                        style={{
                          color: quickTest.passed
                            ? "var(--rl-status-ok)"
                            : "var(--rl-status-warn)",
                        }}
                      >
                        {quickTest.passed ? "ALL PASS" : "ISSUES FOUND"}
                      </span>
                    </div>
                    {quickTest.checks.map((c) => (
                      <div
                        key={c.name}
                        className="flex items-center justify-between gap-2"
                      >
                        <span className="font-medium">{c.name}</span>
                        <span
                          className="font-mono text-xs"
                          style={{
                            color:
                              c.status === "PASS"
                                ? "var(--rl-status-ok)"
                                : "var(--rl-status-warn)",
                          }}
                        >
                          [{c.status}] {c.detail}
                        </span>
                      </div>
                    ))}
                  </div>
                )}
              </>
            )}
          </div>

          {/* Unified Modal Footer */}
          <footer
            className="flex shrink-0 items-center justify-between border-t px-5 py-3"
            style={{
              backgroundColor: "var(--rl-bg-canvas)",
              borderColor: "var(--rl-border-subtle)",
            }}
          >
            <div>
              {activeTab !== "diagnostics" && (
                <button
                  type="button"
                  className="rl-btn text-xs"
                  onClick={() => void onResetTab(activeTab)}
                >
                  Reset This Tab
                </button>
              )}
            </div>
            <div className="flex items-center gap-2">
              <button type="button" className="rl-btn" onClick={onClose}>
                Close
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-primary"
                onClick={() => {
                  void onSavePatch(settings).then(() => {
                    onPushToast("Settings saved", "success");
                    onClose();
                  });
                }}
              >
                Save Settings
              </button>
            </div>
          </footer>
        </section>
      </div>
    </div>
  );
}

function SettingsCard({
  title,
  children,
}: {
  title: string;
  children: React.ReactNode;
}) {
  return (
    <div
      className="space-y-3 rounded-xl border p-4"
      style={{
        backgroundColor: "var(--rl-bg-elevated)",
        borderColor: "var(--rl-border-subtle)",
      }}
    >
      <div className="text-xs font-bold tracking-wide">{title}</div>
      {children}
    </div>
  );
}

function SettingRow({
  label,
  hint,
  children,
}: {
  label: string;
  hint?: string;
  children: React.ReactNode;
}) {
  return (
    <div className="flex flex-wrap items-center justify-between gap-3">
      <div className="min-w-0">
        <div className="font-medium">{label}</div>
        {hint && (
          <div className="text-xs opacity-65" style={{ color: "var(--rl-text-secondary)" }}>
            {hint}
          </div>
        )}
      </div>
      <div className="shrink-0">{children}</div>
    </div>
  );
}

function KpiCard({ label, value }: { label: string; value: string }) {
  return (
    <div
      className="rounded-xl border p-3"
      style={{
        backgroundColor: "var(--rl-bg-elevated)",
        borderColor: "var(--rl-border-subtle)",
      }}
    >
      <div
        className="text-xs font-semibold uppercase tracking-wider opacity-70"
        style={{ color: "var(--rl-text-muted)" }}
      >
        {label}
      </div>
      <div className="rl-kpi-val mt-1 truncate font-mono text-xs font-semibold">
        {value}
      </div>
    </div>
  );
}
