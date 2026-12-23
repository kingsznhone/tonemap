<script lang="ts">
  import ExternalLink from "@lucide/svelte/icons/external-link";
  import Info from "@lucide/svelte/icons/info";
  import { onMount } from "svelte";
  import tonemapIcon from "../../assets/tonemap-icon.png";
  import { i18n } from "../../i18n/i18n.svelte";

  const APP_VERSION = __APP_VERSION__;
  const GITHUB_URL = "https://github.com/kingsznhone/tonemap";
  const MS_STORE_URL = "https://apps.microsoft.com/detail/9NBNGCPGL5B7";
  const CREDITS = [
    { name: "FFmpeg", detail: "LGPL / GPL — Audio & container decoding" },
    { name: "VkFFT & PFFFT", detail: "MIT / BSD — GPU & CPU fallback FFT" },
    { name: "miniaudio", detail: "MIT-0 — Low-latency playback engine" },
    { name: "Svelte 5 & Tailwind CSS", detail: "MIT — Reactive UI layer" },
    { name: "Lucide Icons", detail: "ISC — Vector iconography" },
    { name: "WebView2 & WebGL2", detail: "GPU-accelerated spectrogram rendering" },
  ] as const;

  let triggerEl: HTMLButtonElement;
  let dialogEl: HTMLDialogElement;

  onMount(() => {
    // Fallback for browsers without Invoker Commands (command="show-modal")
    const hasInvokers = "commandForElement" in HTMLButtonElement.prototype;
    const onFallbackClick = () => {
      if (!dialogEl.open) dialogEl.showModal();
    };
    if (!hasInvokers) {
      triggerEl.addEventListener("click", onFallbackClick);
    }

    // Reset returnValue on close so stale values never leak
    const onClose = () => {
      dialogEl.returnValue = "";
    };
    dialogEl.addEventListener("close", onClose);

    // Fallback light-dismiss for browsers without native closedby="any"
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
  {...{ command: "show-modal", commandfor: "about-dialog" } as Record<string, string>}
  class="inline-flex items-center justify-center min-w-8 min-h-8 px-2 rounded-md border border-slate-400/20 bg-transparent text-slate-300 cursor-pointer select-none hover:bg-hover hover:text-slate-100 focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 motion-safe:transition-colors"
  aria-label={i18n.t("btn.about.aria")}
  title={i18n.t("btn.about.tip")}
>
  <Info size={15} aria-hidden="true" />
</button>

<!-- Native modal <dialog>: no role="dialog" or aria-modal needed -->
<dialog
  bind:this={dialogEl}
  id="about-dialog"
  {...{ closedby: "any" } as Record<string, string>}
  aria-labelledby="about-title"
  class="m-auto w-[min(92vw,440px)] max-h-[90vh] p-0 rounded-xl border border-slate-400/25 bg-[#121621] text-slate-100 shadow-2xl overflow-y-auto scroller"
>
  <div class="p-5">
    <!-- Brand Header -->
    <div class="flex items-center gap-3.5 mb-3.5">
      <img
        src={tonemapIcon}
        alt=""
        width="48"
        height="48"
        draggable="false"
        class="w-12 h-12 shrink-0 select-none drop-shadow-[0_2px_10px_rgba(245,158,11,0.28)]"
      />
      <div class="min-w-0">
        <div class="flex items-center gap-2">
          <h1 id="about-title" class="m-0 text-lg font-bold tracking-tight text-slate-50">Tonemap</h1>
          <span
            class="px-1.5 py-0.5 rounded bg-amber-500/15 border border-amber-500/40 text-amber-200 font-mono text-[11px] font-semibold"
          >
            v{APP_VERSION}
          </span>
        </div>
        <p class="m-0 mt-0.5 text-[12.5px] text-slate-400 leading-snug">{i18n.t("about.subtitle")}</p>
      </div>
    </div>

    <!-- Capability Pills -->
    <div class="grid grid-cols-2 gap-1.5 mb-4 text-[11.5px] font-mono text-slate-300">
      <div class="px-2.5 py-1.5 rounded-md bg-[#0b0e15] border border-slate-400/15 truncate">
        C++20 · Vulkan · AVX2
      </div>
      <div class="px-2.5 py-1.5 rounded-md bg-[#0b0e15] border border-slate-400/15 truncate">
        WebGL2 · 60–240 fps
      </div>
      <div class="px-2.5 py-1.5 rounded-md bg-[#0b0e15] border border-slate-400/15 truncate">
        SSWT · Morlet · STFT
      </div>
      <div class="px-2.5 py-1.5 rounded-md bg-[#0b0e15] border border-slate-400/15 truncate">
        EBU R128 · Hi-Res Check
      </div>
    </div>

    <!-- License -->
    <div class="p-3 rounded-lg bg-[#0b0e15] border border-slate-400/15 mb-3.5">
      <div class="flex items-center justify-between gap-2 mb-1">
        <span class="text-xs font-bold uppercase tracking-wider text-slate-400">
          {i18n.t("about.license")}
        </span>
        <span
          class="px-1.5 py-0.5 rounded bg-emerald-500/15 border border-emerald-400/35 text-emerald-200 font-mono text-[11px] font-semibold"
        >
          GPLv3
        </span>
      </div>
      <p class="m-0 text-[12px] text-slate-300 leading-relaxed">{i18n.t("about.licenseDesc")}</p>
    </div>

    <!-- Open Source Credits -->
    <div class="mb-4">
      <div class="text-xs font-bold uppercase tracking-wider text-slate-400 mb-2">
        {i18n.t("about.credits")}
      </div>
      <ul class="list-none m-0 p-0 grid gap-1 text-[12px]">
        {#each CREDITS as item (item.name)}
          <li class="flex items-baseline justify-between gap-2 px-2.5 py-1 rounded bg-[#0d111a]/80">
            <span class="font-semibold text-slate-200 shrink-0">{item.name}</span>
            <span class="text-slate-400 text-[11.5px] truncate">{item.detail}</span>
          </li>
        {/each}
      </ul>
    </div>

    <!-- Footer: GitHub + Microsoft Store links + Close Form -->
    <div class="flex items-center justify-between gap-2.5">
      <div class="flex items-center gap-2 min-w-0">
        <a
          href={GITHUB_URL}
          target="_blank"
          rel="noopener noreferrer"
          title="github.com/kingsznhone/tonemap"
          class="inline-flex items-center gap-1.5 px-2.5 py-1.5 rounded-md border border-slate-400/20 bg-elevated text-slate-300 text-[12px] font-medium no-underline hover:bg-hover hover:text-white hover:border-slate-400/40 focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 transition-colors"
        >
          <svg viewBox="0 0 16 16" class="w-3.5 h-3.5 fill-current shrink-0" aria-hidden="true">
            <path
              d="M8 0C3.58 0 0 3.58 0 8a8 8 0 0 0 5.47 7.59c.4.07.55-.17.55-.38 0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01 1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07-1.78-.2-3.64-.89-3.64-3.95 0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82a7.6 7.6 0 0 1 4 0c1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65 3.95.29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38A8 8 0 0 0 16 8c0-4.42-3.58-8-8-8Z"
            />
          </svg>
          <span>GitHub</span>
          <ExternalLink size={11} class="opacity-65 shrink-0" aria-hidden="true" />
        </a>

        <a
          href={MS_STORE_URL}
          target="_blank"
          rel="noopener noreferrer"
          title={i18n.t("about.storeTip")}
          aria-label={i18n.t("about.storeTip")}
          class="inline-flex items-center gap-1.5 px-2.5 py-1.5 rounded-md border border-sky-400/25 bg-sky-500/10 text-sky-200 text-[12px] font-medium no-underline hover:bg-sky-500/20 hover:text-white hover:border-sky-400/45 focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 transition-colors"
        >
          <svg viewBox="0 0 16 16" class="w-3.5 h-3.5 fill-current shrink-0" aria-hidden="true">
            <path d="M1 1h6.3v6.3H1V1zm7.7 0H15v6.3H8.7V1zM1 8.7h6.3V15H1V8.7zm7.7 0H15V15H8.7V8.7z" />
          </svg>
          <span>Microsoft Store</span>
          <ExternalLink size={11} class="opacity-70 shrink-0" aria-hidden="true" />
        </a>
      </div>

      <form method="dialog" class="m-0 shrink-0">
        <!-- svelte-ignore a11y_autofocus -->
        <button
          type="submit"
          value="close"
          autofocus
          class="px-4 py-1.5 rounded-md border border-amber-500/55 bg-amber-500/20 text-amber-100 text-[13px] font-medium cursor-pointer hover:bg-amber-500/30 focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1"
        >
          {i18n.t("about.close")}
        </button>
      </form>
    </div>
  </div>
</dialog>
