<script lang="ts">
  import type { Snippet } from "svelte";

  interface Props {
    title: string;
    collapsed: boolean;
    onToggle: () => void;
    badge?: Snippet;
  }

  let { title, collapsed, onToggle, badge }: Props = $props();
</script>

<button
  type="button"
  class="w-full flex items-center justify-between gap-2 bg-transparent border-0 p-0 text-left cursor-pointer group select-none focus-visible:outline-2 focus-visible:outline-sky-400 rounded"
  aria-expanded={!collapsed}
  onclick={onToggle}
>
  <span class="inline-flex items-center gap-1.5 min-w-0">
    <svg
      width="12"
      height="12"
      viewBox="0 0 16 16"
      fill="none"
      aria-hidden="true"
      class={`shrink-0 text-slate-500 group-hover:text-slate-300 transition-transform duration-150 ${collapsed ? "-rotate-90" : ""}`}
    >
      <path
        d="M4 6l4 4 4-4"
        stroke="currentColor"
        stroke-width="1.8"
        stroke-linecap="round"
        stroke-linejoin="round"
      />
    </svg>
    <span
      class="text-xs font-bold uppercase tracking-wider text-slate-400 group-hover:text-slate-200 truncate"
    >
      {title}
    </span>
  </span>
  {#if badge}
    <span class="shrink-0">
      {@render badge()}
    </span>
  {/if}
</button>
