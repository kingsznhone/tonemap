<script lang="ts">
  import { type AudioDocumentMeta, formatTimeSec } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    doc: AudioDocumentMeta | null;
    collapsed: boolean;
    onToggleCollapse: () => void;
  }

  let { doc, collapsed, onToggleCollapse }: Props = $props();

  const docFileName = $derived(
    doc ? (doc.filePath.split(/[\\/]/).pop() ?? doc.filePath) : i18n.t("file.none"),
  );
  const channelLabel = $derived(
    !doc
      ? ""
      : doc.channels === 1
        ? i18n.t("info.ch.mono")
        : doc.channels === 2
          ? i18n.t("info.ch.stereo")
          : `${doc.channels}ch`,
  );
</script>

<section class={`border-b border-slate-400/15 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3 mb-3.5"}`}>
  <div class={collapsed ? "" : "mb-1.5"}>
    <SectionHeader title={i18n.t("sec.audioInfo")} {collapsed} onToggle={onToggleCollapse} />
  </div>
  {#if !collapsed}
    <div class="text-[12.5px] font-medium text-slate-100 break-all leading-snug" title={doc?.filePath ?? ""}>
      {docFileName}
    </div>
    {#if doc}
      <div class="flex flex-wrap gap-1.5 mt-1.5 text-[11px] font-mono text-slate-300">
        <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
          {doc.codec.toUpperCase()}
        </span>
        <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
          {(doc.sampleRate / 1000).toFixed(1)} kHz
        </span>
        <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{channelLabel}</span>
        {#if doc.bitDepth > 0}
          <span
            class={`px-1.5 py-0.5 rounded border ${
              doc.isFloatPcm
                ? "bg-amber-500/12 border-amber-400/35 text-amber-200"
                : "bg-elevated border-slate-400/15"
            }`}
          >
            {doc.bitDepth}-bit{doc.isFloatPcm ? " float" : ""}
          </span>
        {/if}
        {#if doc.bitrate > 0}
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
            {Math.round(doc.bitrate / 1000)} kbps
          </span>
        {/if}
        <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
          {formatTimeSec(doc.durationSec)}
        </span>
      </div>
    {/if}
  {/if}
</section>
