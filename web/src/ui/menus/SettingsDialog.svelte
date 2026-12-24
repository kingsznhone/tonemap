<script lang="ts">
  import RotateCcw from "@lucide/svelte/icons/rotate-ccw";
  import Settings from "@lucide/svelte/icons/settings";
  import X from "@lucide/svelte/icons/x";
  import { onMount } from "svelte";
  import type { ComputeBackendInfo } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";

  interface Props {
    smoothAnimations: boolean;
    computeBackend?: ComputeBackendInfo | null;
    onToggleSmoothAnimations: () => void;
    onResetAllSettings: () => void;
  }

  let {
    smoothAnimations,
    computeBackend = null,
    onToggleSmoothAnimations,
    onResetAllSettings,
  }: Props = $props();

  let triggerEl: HTMLButtonElement;
  let dialogEl: HTMLDialogElement;
  let confirmReset = $state(false);
  let confirmTimer = 0;

  function disarmReset(): void {
    confirmReset = false;
    window.clearTimeout(confirmTimer);
  }

  function handleResetClick(): void {
    if (!confirmReset) {
      confirmReset = true;
      window.clearTimeout(confirmTimer);
      confirmTimer = window.setTimeout(() => {
        confirmReset = false;
      }, 4000);
      return;
    }
    disarmReset();
    onResetAllSettings();
  }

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
      disarmReset();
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
      disarmReset();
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
  {...{ command: "show-modal", commandfor: "settings-dialog" } as Record<string, string>}
  class="inline-flex items-center justify-center min-w-8 min-h-8 px-2 rounded-md border border-slate-400/20 bg-transparent text-slate-300 cursor-pointer select-none hover:bg-hover hover:text-slate-100 focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 motion-safe:transition-colors"
  aria-label={i18n.t("btn.settings.aria")}
  title={i18n.t("btn.settings.tip")}
>
  <Settings size={15} aria-hidden="true" />
</button>

<dialog
  bind:this={dialogEl}
  id="settings-dialog"
  {...{ closedby: "any" } as Record<string, string>}
  aria-labelledby="settings-title"
  class="m-auto w-[min(92vw,440px)] max-h-[90vh] p-0 rounded-xl border border-slate-400/25 bg-[#121621] text-slate-100 shadow-2xl overflow-y-auto scroller"
>
  <div class="p-5">
    <div class="flex items-center justify-between gap-3 mb-4">
      <div class="flex items-center gap-2">
        <Settings size={17} class="text-sky-300 shrink-0" aria-hidden="true" />
        <h2 id="settings-title" class="m-0 text-[15.5px] font-semibold tracking-tight text-slate-50">
          {i18n.t("settings.title")}
        </h2>
      </div>
      <button
        type="button"
        class="inline-flex items-center justify-center w-7 h-7 rounded-md border border-slate-400/20 bg-transparent text-slate-400 hover:bg-hover hover:text-white cursor-pointer"
        aria-label={i18n.t("about.close")}
        onclick={() => dialogEl.close()}
      >
        <X size={14} aria-hidden="true" />
      </button>
    </div>

    <!-- Viewport & Motion -->
    <div class="mb-4 pb-4 border-b border-slate-400/15">
      <div class="text-[11px] font-semibold uppercase tracking-wider text-slate-400 mb-2.5">
        {i18n.t("settings.sec.viewport")}
      </div>
      <div class="flex items-start justify-between gap-3">
        <div class="min-w-0">
          <div class="text-[13px] font-medium text-slate-100">{i18n.t("settings.smoothAnim")}</div>
          <p class="m-0 mt-0.5 text-[11.5px] text-slate-400 leading-relaxed">
            {i18n.t("settings.smoothAnimDesc")}
          </p>
        </div>
        <button
          type="button"
          role="switch"
          aria-checked={smoothAnimations}
          aria-label={i18n.t("settings.smoothAnim")}
          class={`relative inline-flex h-5 w-9 shrink-0 mt-0.5 items-center rounded-full border transition-colors cursor-pointer ${
            smoothAnimations ? "bg-sky-500/35 border-sky-400/70" : "bg-[#0b0e15] border-slate-400/25"
          }`}
          onclick={onToggleSmoothAnimations}
        >
          <span
            class={`inline-block h-3.5 w-3.5 rounded-full transition-transform ${
              smoothAnimations ? "translate-x-4.5 bg-sky-300" : "translate-x-0.5 bg-slate-500"
            }`}
          ></span>
        </button>
      </div>
    </div>

    <!-- Compute Backend -->
    {#if computeBackend}
      <div class="mb-4 pb-4 border-b border-slate-400/15">
        <div class="text-[11px] font-semibold uppercase tracking-wider text-slate-400 mb-2">
          {i18n.t("settings.sec.engine")}
        </div>
        <div
          class="px-3 py-2 rounded-lg bg-[#0b0e15] border border-slate-400/15 font-mono text-[12px] text-slate-300 truncate"
          title={computeBackend.deviceName}
        >
          {computeBackend.kind === "cpu"
            ? computeBackend.deviceName || "CPU (AVX2 / PFFFT)"
            : `Vulkan ${computeBackend.apiVersion} · ${computeBackend.deviceName}`}
        </div>
      </div>
    {/if}

    <!-- Reset Defaults -->
    <div class="mb-5">
      <div class="text-[11px] font-semibold uppercase tracking-wider text-slate-400 mb-2.5">
        {i18n.t("settings.sec.reset")}
      </div>
      <div class="flex items-center justify-between gap-3">
        <p class="m-0 text-[11.5px] text-slate-400 leading-relaxed">
          {i18n.t("settings.resetAllDesc")}
        </p>
        <button
          type="button"
          class={`inline-flex items-center gap-1.5 shrink-0 px-3 py-1.5 rounded-md border text-[12px] font-medium cursor-pointer transition-colors ${
            confirmReset
              ? "border-rose-400/80 bg-rose-500/25 text-rose-100 hover:bg-rose-500/35"
              : "border-slate-400/25 bg-elevated text-slate-200 hover:border-rose-400/50 hover:text-rose-200 hover:bg-rose-500/10"
          }`}
          onclick={handleResetClick}
        >
          <RotateCcw size={13} aria-hidden="true" />
          <span>{confirmReset ? i18n.t("settings.resetConfirm") : i18n.t("settings.resetAll")}</span>
        </button>
      </div>
    </div>

    <div class="flex justify-end">
      <button
        type="button"
        class="px-3.5 py-1.5 rounded-md border border-slate-400/25 bg-elevated text-slate-100 text-[12.5px] font-medium cursor-pointer hover:bg-hover"
        onclick={() => dialogEl.close()}
      >
        {i18n.t("about.close")}
      </button>
    </div>
  </div>
</dialog>
