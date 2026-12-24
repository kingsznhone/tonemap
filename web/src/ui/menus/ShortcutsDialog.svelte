<script lang="ts">
  import Keyboard from "@lucide/svelte/icons/keyboard";
  import X from "@lucide/svelte/icons/x";
  import { onMount } from "svelte";
  import type { TranslationKey } from "../../i18n/locales/en";
  import { i18n } from "../../i18n/i18n.svelte";

  type KeyCategory = "playback" | "view" | "monitor" | "nav" | "file";

  interface KeyBinding {
    combo: string;
    descKey: TranslationKey;
  }

  interface KeyDef {
    id: string;
    label: string;
    sub?: string;
    width?: number; // in u (1u = standard keycap)
    category?: KeyCategory;
    ctrlOnly?: boolean;
    bindings?: KeyBinding[];
  }

  const CATEGORY_STYLES: Record<
    KeyCategory,
    { key: string; active: string; dot: string; badge: string; labelKey: TranslationKey }
  > = {
    playback: {
      key: "border-emerald-400/55 bg-emerald-500/14 text-emerald-100 hover:bg-emerald-500/24 hover:border-emerald-300",
      active: "ring-2 ring-emerald-400/75 bg-emerald-500/28 border-emerald-300",
      dot: "bg-emerald-400",
      badge: "border-emerald-400/45 bg-emerald-500/15 text-emerald-200",
      labelKey: "sc.cat.playback",
    },
    view: {
      key: "border-sky-400/55 bg-sky-500/14 text-sky-100 hover:bg-sky-500/24 hover:border-sky-300",
      active: "ring-2 ring-sky-400/75 bg-sky-500/28 border-sky-300",
      dot: "bg-sky-400",
      badge: "border-sky-400/45 bg-sky-500/15 text-sky-200",
      labelKey: "sc.cat.view",
    },
    monitor: {
      key: "border-amber-400/55 bg-amber-500/14 text-amber-100 hover:bg-amber-500/24 hover:border-amber-300",
      active: "ring-2 ring-amber-400/75 bg-amber-500/28 border-amber-300",
      dot: "bg-amber-400",
      badge: "border-amber-400/45 bg-amber-500/15 text-amber-200",
      labelKey: "sc.cat.monitor",
    },
    nav: {
      key: "border-violet-400/55 bg-violet-500/14 text-violet-100 hover:bg-violet-500/24 hover:border-violet-300",
      active: "ring-2 ring-violet-400/75 bg-violet-500/28 border-violet-300",
      dot: "bg-violet-400",
      badge: "border-violet-400/45 bg-violet-500/15 text-violet-200",
      labelKey: "sc.cat.nav",
    },
    file: {
      key: "border-rose-400/50 bg-rose-500/12 text-rose-100 hover:bg-rose-500/22 hover:border-rose-300",
      active: "ring-2 ring-rose-400/75 bg-rose-500/26 border-rose-300",
      dot: "bg-rose-400",
      badge: "border-rose-400/45 bg-rose-500/15 text-rose-200",
      labelKey: "sc.cat.file",
    },
  };

  const MAIN_ROWS: readonly KeyDef[][] = [
    [
      {
        id: "esc",
        label: "Esc",
        sub: "Exit",
        width: 1.15,
        category: "playback",
        bindings: [{ combo: "Esc", descKey: "sc.esc" }],
      },
      {
        id: "1",
        label: "1",
        sub: "Mel",
        category: "view",
        bindings: [{ combo: "1 / 2 / 3", descKey: "sc.scale" }],
      },
      {
        id: "2",
        label: "2",
        sub: "Lin",
        category: "view",
        bindings: [{ combo: "1 / 2 / 3", descKey: "sc.scale" }],
      },
      {
        id: "3",
        label: "3",
        sub: "Log",
        category: "view",
        bindings: [{ combo: "1 / 2 / 3", descKey: "sc.scale" }],
      },
      { id: "4", label: "4" },
      { id: "5", label: "5" },
      { id: "6", label: "6" },
      { id: "7", label: "7" },
      { id: "8", label: "8" },
      { id: "9", label: "9" },
      {
        id: "0",
        label: "0",
        sub: "Fit",
        category: "nav",
        ctrlOnly: true,
        bindings: [{ combo: "Ctrl+0", descKey: "sc.resetZoom" }],
      },
      {
        id: "minus",
        label: "-",
        sub: "Time−",
        category: "nav",
        bindings: [{ combo: "− / +", descKey: "sc.wheel" }],
      },
      {
        id: "equal",
        label: "=",
        sub: "Time+",
        category: "nav",
        bindings: [{ combo: "− / +", descKey: "sc.wheel" }],
      },
      { id: "bksp", label: "⌫", width: 1.65 },
    ],
    [
      { id: "tab", label: "Tab", width: 1.45 },
      { id: "q", label: "Q" },
      {
        id: "w",
        label: "W",
        sub: "Mid",
        category: "monitor",
        bindings: [{ combo: "W A S D X", descKey: "sc.channel" }],
      },
      { id: "e", label: "E" },
      {
        id: "r",
        label: "R",
        sub: "Loop",
        category: "playback",
        bindings: [{ combo: "R", descKey: "sc.loop" }],
      },
      {
        id: "t",
        label: "T",
        sub: "Mode",
        category: "view",
        bindings: [{ combo: "T", descKey: "sc.transform" }],
      },
      { id: "y", label: "Y" },
      { id: "u", label: "U" },
      {
        id: "i",
        label: "I",
        sub: "Strip",
        category: "view",
        bindings: [{ combo: "I", descKey: "btn.wave.tip" }],
      },
      {
        id: "o",
        label: "O",
        sub: "Slice",
        category: "view",
        bindings: [{ combo: "O", descKey: "btn.slice.tip" }],
      },
      {
        id: "p",
        label: "P",
        sub: "Panel",
        category: "view",
        bindings: [{ combo: "P", descKey: "btn.panel.tip" }],
      },
      { id: "lb", label: "[" },
      { id: "rb", label: "]" },
      { id: "bs", label: "\\", width: 1.35 },
    ],
    [
      { id: "caps", label: "Caps", width: 1.75 },
      {
        id: "a",
        label: "A",
        sub: "L",
        category: "monitor",
        bindings: [{ combo: "W A S D X", descKey: "sc.channel" }],
      },
      {
        id: "s",
        label: "S",
        sub: "Mix",
        category: "monitor",
        bindings: [
          { combo: "W A S D X", descKey: "sc.channel" },
          { combo: "Ctrl+S", descKey: "sc.exportPng" },
        ],
      },
      {
        id: "d",
        label: "D",
        sub: "R",
        category: "monitor",
        bindings: [{ combo: "W A S D X", descKey: "sc.channel" }],
      },
      {
        id: "f",
        label: "F",
        sub: "Follow",
        category: "playback",
        bindings: [
          { combo: "F", descKey: "sc.follow" },
          { combo: "Shift+F", descKey: "sc.followMode" },
        ],
      },
      {
        id: "g",
        label: "G",
        sub: "Grid",
        category: "view",
        bindings: [{ combo: "G", descKey: "sc.grid" }],
      },
      {
        id: "h",
        label: "H",
        sub: "Harm",
        category: "view",
        bindings: [
          { combo: "H", descKey: "sc.harmonics" },
          { combo: "Ctrl+H / Shift+H", descKey: "sc.harmonicSnapPin" },
        ],
      },
      { id: "j", label: "J" },
      { id: "k", label: "K" },
      { id: "l", label: "L" },
      { id: "semi", label: ";" },
      { id: "quot", label: "'" },
      { id: "enter", label: "Enter", width: 2.05 },
    ],
    [
      {
        id: "lshift",
        label: "Shift",
        sub: "Zoom",
        width: 2.25,
        category: "nav",
        bindings: [
          { combo: "Shift+Drag", descKey: "sc.shiftDrag" },
          { combo: "Shift+H", descKey: "sc.harmonicSnapPin" },
          { combo: "Shift+F", descKey: "sc.followMode" },
        ],
      },
      { id: "z", label: "Z" },
      {
        id: "x",
        label: "X",
        sub: "Side",
        category: "monitor",
        bindings: [{ combo: "W A S D X", descKey: "sc.channel" }],
      },
      {
        id: "c",
        label: "C",
        sub: "2D",
        category: "view",
        bindings: [{ combo: "C", descKey: "sc.sliceView" }],
      },
      {
        id: "v",
        label: "V",
        sub: "Pan",
        category: "view",
        bindings: [{ combo: "V", descKey: "sc.stereoPan" }],
      },
      { id: "b", label: "B" },
      { id: "n", label: "N" },
      { id: "m", label: "M" },
      { id: "comma", label: "," },
      { id: "dot", label: "." },
      { id: "slash", label: "/" },
      { id: "rshift", label: "Shift", width: 2.55 },
    ],
    [
      {
        id: "lctrl",
        label: "Ctrl",
        sub: "Sel",
        width: 1.45,
        category: "nav",
        bindings: [
          { combo: "Ctrl+Drag", descKey: "sc.ctrlDrag" },
          { combo: "Ctrl+Dbl-Click", descKey: "sc.ctrlDblClick" },
          { combo: "Ctrl+↑↓←→", descKey: "sc.panArrows" },
        ],
      },
      { id: "win", label: "❖", width: 1.15 },
      {
        id: "lalt",
        label: "Alt",
        sub: "Solo",
        width: 1.35,
        category: "playback",
        bindings: [
          { combo: "Alt+Drag", descKey: "sc.altDrag" },
          { combo: "Alt+Dbl-Click", descKey: "sc.altDblClick" },
          { combo: "Alt+Wheel", descKey: "sc.ctrlWheel" },
          { combo: "Alt+↑ / ↓", descKey: "sc.ctrlWheel" },
          { combo: "Alt+← / →", descKey: "sc.wheel" },
        ],
      },
      {
        id: "space",
        label: "Space",
        sub: "Play / Pause",
        width: 5.85,
        category: "playback",
        bindings: [{ combo: "Space", descKey: "sc.playPause" }],
      },
      { id: "ralt", label: "Alt", width: 1.35 },
      { id: "rctrl", label: "Ctrl", width: 1.65 },
      {
        id: "left",
        label: "←",
        sub: "−5s",
        category: "playback",
        bindings: [
          { combo: "← / →", descKey: "sc.seekAudio" },
          { combo: "Alt+← / →", descKey: "sc.wheel" },
          { combo: "Ctrl+↑↓←→", descKey: "sc.panArrows" },
        ],
      },
      {
        id: "updown",
        label: "↑↓",
        sub: "Freq",
        category: "nav",
        bindings: [
          { combo: "Alt+↑ / ↓", descKey: "sc.ctrlWheel" },
          { combo: "Ctrl+↑↓←→", descKey: "sc.panArrows" },
        ],
      },
      {
        id: "right",
        label: "→",
        sub: "+5s",
        category: "playback",
        bindings: [
          { combo: "← / →", descKey: "sc.seekAudio" },
          { combo: "Alt+← / →", descKey: "sc.wheel" },
          { combo: "Ctrl+↑↓←→", descKey: "sc.panArrows" },
        ],
      },
    ],
  ];

  const GESTURES: readonly { combo: string; descKey: TranslationKey }[] = [
    { combo: "Click", descKey: "sc.click" },
    { combo: "Drag", descKey: "sc.drag" },
    { combo: "Wheel", descKey: "sc.wheel" },
    { combo: "Alt+Wheel / 2D Wheel", descKey: "sc.ctrlWheel" },
    { combo: "Shift + Drag", descKey: "sc.shiftDrag" },
    { combo: "Ctrl + Drag", descKey: "sc.ctrlDrag" },
    { combo: "Ctrl + Dbl-Click", descKey: "sc.ctrlDblClick" },
    { combo: "Alt + Drag", descKey: "sc.altDrag" },
    { combo: "Alt + Dbl-Click", descKey: "sc.altDblClick" },
    { combo: "2D Drag", descKey: "sc.sliceDrag" },
    { combo: "Dbl-Click", descKey: "sc.dblClick" },
  ];

  const CATEGORY_ORDER: readonly KeyCategory[] = ["playback", "view", "monitor", "nav"];

  function isKeyBound(k: KeyDef): boolean {
    return Boolean(k.category && k.bindings?.length);
  }

  function keyCapClass(k: KeyDef, activeId: string | undefined): string {
    if (k.category && k.bindings?.length) {
      const style = CATEGORY_STYLES[k.category];
      const activeCls = activeId === k.id ? style.active : "";
      return `${style.key} cursor-pointer ${activeCls}`;
    }
    return "border-slate-700/45 bg-[#0e131e] text-slate-600 cursor-default";
  }

  let triggerEl: HTMLButtonElement;
  let dialogEl: HTMLDialogElement;
  let selectedKey = $state<KeyDef | null>(null);

  onMount(() => {
    const hasInvokers = "commandForElement" in HTMLButtonElement.prototype;
    const onFallbackClick = () => {
      if (!dialogEl.open) dialogEl.showModal();
    };
    if (!hasInvokers) {
      triggerEl.addEventListener("click", onFallbackClick);
    }

    const onClose = () => {
      dialogEl.returnValue = "";
      selectedKey = null;
    };
    dialogEl.addEventListener("close", onClose);

    const hasClosedBy = "closedBy" in HTMLDialogElement.prototype;
    let pressedOutside = false;
    const isOutside = (ev: PointerEvent) => {
      const r = dialogEl.getBoundingClientRect();
      return ev.clientX < r.left || ev.clientX > r.right || ev.clientY < r.top || ev.clientY > r.bottom;
    };
    const onPointerDown = (ev: PointerEvent) => {
      pressedOutside = isOutside(ev);
    };
    const onPointerUp = (ev: PointerEvent) => {
      if (pressedOutside && isOutside(ev)) dialogEl.close();
    };
    if (!hasClosedBy) {
      dialogEl.addEventListener("pointerdown", onPointerDown);
      dialogEl.addEventListener("pointerup", onPointerUp);
    }

    return () => {
      if (!hasInvokers) triggerEl.removeEventListener("click", onFallbackClick);
      dialogEl.removeEventListener("close", onClose);
      if (!hasClosedBy) {
        dialogEl.removeEventListener("pointerdown", onPointerDown);
        dialogEl.removeEventListener("pointerup", onPointerUp);
      }
    };
  });
</script>

<button
  bind:this={triggerEl}
  type="button"
  {...{ command: "show-modal", commandfor: "shortcuts-dialog" } as Record<string, string>}
  class="inline-flex items-center justify-center min-w-8 min-h-8 px-2 rounded-md border border-slate-400/20 bg-transparent text-slate-300 cursor-pointer select-none hover:bg-hover hover:text-slate-100 focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 motion-safe:transition-colors"
  aria-label={i18n.t("btn.shortcuts.aria")}
  title={i18n.t("btn.shortcuts.tip")}
>
  <Keyboard size={15} aria-hidden="true" />
</button>

<dialog
  bind:this={dialogEl}
  id="shortcuts-dialog"
  {...{ closedby: "any" } as Record<string, string>}
  aria-labelledby="shortcuts-title"
  class="m-auto w-[min(94vw,760px)] max-h-[90vh] p-0 rounded-xl border border-slate-400/25 bg-[#121621] text-slate-100 shadow-2xl overflow-y-auto scroller"
>
  <div class="p-5">
    <!-- Header -->
    <div class="flex items-start justify-between gap-3 mb-3.5">
      <div class="min-w-0">
        <div class="flex items-center gap-2">
          <Keyboard size={18} class="text-sky-300 shrink-0" aria-hidden="true" />
          <h1 id="shortcuts-title" class="m-0 text-base font-bold tracking-tight text-slate-50">
            {i18n.t("sec.controls")}
          </h1>
        </div>
        <p class="m-0 mt-0.5 text-[12px] text-slate-400">{i18n.t("sc.modal.hoverHint")}</p>
      </div>
      <button
        type="button"
        class="inline-flex items-center justify-center w-7 h-7 rounded-md border border-slate-400/20 bg-elevated text-slate-400 hover:text-white hover:border-slate-400/40 cursor-pointer shrink-0"
        aria-label={i18n.t("about.close")}
        onclick={() => dialogEl.close()}
      >
        <X size={14} aria-hidden="true" />
      </button>
    </div>

    <!-- Category Legend -->
    <div class="flex flex-wrap items-center gap-2 mb-3 text-[11px]">
      {#each CATEGORY_ORDER as cat (cat)}
        <span
          class={`inline-flex items-center gap-1.5 px-2 py-0.5 rounded-full border ${CATEGORY_STYLES[cat].badge}`}
        >
          <span class={`w-1.5 h-1.5 rounded-full ${CATEGORY_STYLES[cat].dot}`} aria-hidden="true"></span>
          <span>{i18n.t(CATEGORY_STYLES[cat].labelKey)}</span>
        </span>
      {/each}
    </div>

    <!-- Visual Physical Keyboard -->
    <div
      class="p-2.5 rounded-lg bg-[#090c13] border border-slate-400/20 overflow-x-auto scroller select-none"
      role="group"
      aria-label={i18n.t("sec.controls")}
    >
      <div class="flex flex-col gap-1.5 min-w-[640px]">
        {#each MAIN_ROWS as row, rIdx (rIdx)}
          <div class="flex gap-1.5">
            {#each row as k (k.id)}
              <button
                type="button"
                disabled={!isKeyBound(k)}
                style={`flex: ${k.width ?? 1} 0 0%`}
                class={`relative h-11 px-1 rounded-md border flex flex-col items-center justify-center leading-tight transition-all ${keyCapClass(k, selectedKey?.id)}`}
                onmouseenter={() => {
                  if (isKeyBound(k)) selectedKey = k;
                }}
                onfocus={() => {
                  if (isKeyBound(k)) selectedKey = k;
                }}
                onclick={() => {
                  if (isKeyBound(k)) selectedKey = k;
                }}
              >
                {#if k.ctrlOnly}
                  <span
                    class="absolute top-0.5 right-1 text-[8px] font-mono opacity-70 leading-none"
                    aria-hidden="true"
                  >
                    ^
                  </span>
                {/if}
                <span class="font-mono text-[11.5px] font-semibold">{k.label}</span>
                {#if k.sub}
                  <span class="text-[8.5px] font-medium opacity-85 truncate max-w-full mt-0.5">
                    {k.sub}
                  </span>
                {/if}
              </button>
            {/each}
          </div>
        {/each}
      </div>
    </div>

    <!-- Active Key Detail Bar -->
    <div
      class="mt-2.5 min-h-11 px-3 py-2 rounded-lg bg-[#0d111a] border border-slate-400/20 flex flex-wrap items-center gap-x-4 gap-y-1.5 text-[12px]"
    >
      {#if selectedKey?.bindings?.length}
        {#each selectedKey.bindings as b, i (i)}
          <span class="inline-flex items-center gap-2">
            <kbd
              class={`px-1.5 py-0.5 rounded border font-mono text-[11px] font-semibold ${
                selectedKey.category
                  ? CATEGORY_STYLES[selectedKey.category].badge
                  : "border-slate-400/30 bg-elevated text-slate-100"
              }`}
            >
              {b.combo}
            </kbd>
            <span class="text-slate-200">{i18n.t(b.descKey)}</span>
          </span>
        {/each}
      {:else}
        <span class="text-slate-400">{i18n.t("sc.modal.hoverHint")}</span>
      {/if}
    </div>

    <!-- Mouse & Trackpad Gestures -->
    <div class="mt-4">
      <div class="text-[11px] font-semibold uppercase tracking-wider text-slate-400 mb-2">
        {i18n.t("sc.modal.gestures")}
      </div>
      <div class="grid grid-cols-1 sm:grid-cols-2 gap-1.5 text-[12px]">
        {#each GESTURES as g (g.combo)}
          <div
            class="flex items-center justify-between gap-2 px-2.5 py-1.5 rounded-md bg-[#0d111a] border border-slate-400/15"
          >
            <kbd
              class="px-1.5 py-0.5 rounded border border-slate-400/30 bg-elevated text-slate-100 font-mono text-[11px] shrink-0"
            >
              {g.combo}
            </kbd>
            <span class="text-slate-300 text-right truncate">{i18n.t(g.descKey)}</span>
          </div>
        {/each}
      </div>
    </div>
  </div>
</dialog>
