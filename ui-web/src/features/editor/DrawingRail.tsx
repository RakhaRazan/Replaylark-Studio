import type { EditorToolId } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

export interface DrawingRailProps {
  activeTool: EditorToolId;
  onSelectTool: (tool: EditorToolId) => void;
  embedded?: boolean;
}

interface ToolDef {
  id: EditorToolId;
  labelKey: string;
  shortcut: string;
  icon: React.ReactNode;
}

const TOOLS: ToolDef[] = [
  {
    id: "select",
    labelKey: "telestration.tool_select",
    shortcut: "V",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <path d="m4 4 7.07 17 2.51-7.39L21 11.07z" />
      </svg>
    ),
  },
  {
    id: "player_ring",
    labelKey: "telestration.tool_ring",
    shortcut: "1",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <ellipse cx="12" cy="14" rx="8" ry="4" />
        <circle cx="12" cy="8" r="2.5" />
      </svg>
    ),
  },
  {
    id: "spotlight",
    labelKey: "telestration.tool_spotlight",
    shortcut: "2",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <path d="M9 3h6l4 15H5L9 3z" />
        <ellipse cx="12" cy="18" rx="7" ry="2.5" />
      </svg>
    ),
  },
  {
    id: "arrow_path",
    labelKey: "telestration.tool_arrow",
    shortcut: "3",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <path d="M5 19Q12 8 19 5" />
        <path d="M14 5h5v5" />
      </svg>
    ),
  },
  {
    id: "zone_polygon",
    labelKey: "telestration.tool_zone",
    shortcut: "4",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <polygon points="5,7 17,4 20,16 8,19" />
      </svg>
    ),
  },
  {
    id: "ruler_measure",
    labelKey: "telestration.tool_ruler",
    shortcut: "5",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <line x1="4" y1="20" x2="20" y2="4" />
        <line x1="4" y1="16" x2="4" y2="20" />
        <line x1="4" y1="20" x2="8" y2="20" />
        <line x1="16" y1="4" x2="20" y2="4" />
        <line x1="20" y1="4" x2="20" y2="8" />
      </svg>
    ),
  },
  {
    id: "offside_line",
    labelKey: "telestration.tool_offside",
    shortcut: "6",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <line x1="12" y1="3" x2="12" y2="21" strokeDasharray="3 2" />
        <path d="M5 12h4M15 12h4" />
      </svg>
    ),
  },
  {
    id: "connected_line",
    labelKey: "telestration.tool_connected",
    shortcut: "7",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <circle cx="5" cy="17" r="2.2" />
        <circle cx="12" cy="7" r="2.2" />
        <circle cx="19" cy="15" r="2.2" />
        <path d="M6.6 15.2 10.6 8.8M13.6 8.6l3.9 4.7" />
      </svg>
    ),
  },
  {
    id: "text_callout",
    labelKey: "telestration.tool_text",
    shortcut: "8",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <path d="M4 7V5h16v2M12 5v14M9 19h6" />
      </svg>
    ),
  },
  {
    id: "magnifier",
    labelKey: "magnifier.tool",
    shortcut: "9",
    icon: (
      <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
        <circle cx="11" cy="11" r="7" />
        <path d="m21 21-4.3-4.3" />
        <path d="M11 8v6M8 11h6" />
      </svg>
    ),
  },
];

export function DrawingRail({
  activeTool,
  onSelectTool,
  embedded = false,
}: DrawingRailProps) {
  const { t } = useI18n();

  return (
    <aside
      className={
        embedded
          ? "flex w-full flex-col items-center gap-1 py-0.5"
          : "rl-surface flex w-13 shrink-0 flex-col items-center gap-1 border-r py-2"
      }
      aria-label="Telestration Tools"
    >
      {TOOLS.map((tool) => {
        const active = activeTool === tool.id;
        return (
          <button
            key={tool.id}
            type="button"
            onClick={() => onSelectTool(tool.id)}
            title={`${t(tool.labelKey)} [${tool.shortcut}]`}
            className="group relative flex h-9 w-9 items-center justify-center rounded-lg border transition-colors"
            style={{
              backgroundColor: active ? "var(--rl-accent)" : "transparent",
              borderColor: active ? "var(--rl-accent-highlight)" : "transparent",
              color: active ? "#ffffff" : "var(--rl-text-secondary)",
            }}
          >
            {tool.icon}
            <span
              className="pointer-events-none absolute right-0.5 bottom-0.5 font-mono text-[8px] font-bold opacity-60"
              style={{ color: active ? "#ffffff" : "var(--rl-text-muted)" }}
            >
              {tool.shortcut}
            </span>
          </button>
        );
      })}
    </aside>
  );
}
