<script lang="ts">
  import ChevronDown from "@lucide/svelte/icons/chevron-down";
  import Globe from "@lucide/svelte/icons/globe";
  import { onMount } from "svelte";
  import { i18n, type Locale } from "../../i18n/i18n.svelte";

  interface Props {
    onSelect: () => void;
  }

  let { onSelect }: Props = $props();

  let triggerEl: HTMLButtonElement;
  let popoverEl: HTMLDivElement;
  let groupEl: HTMLDivElement;
  let open = $state(false);
  let enterOnOpen = false;
  let pointerOpening = false;
  let closeTimer = 0;

  function getMenuItems(): HTMLButtonElement[] {
    return Array.from(groupEl.querySelectorAll<HTMLButtonElement>("button")).filter(
      (b) => !b.disabled && b.getAttribute("aria-disabled") !== "true",
    );
  }

  function positionFallback(): void {
    if (CSS.supports("position-area: block-end")) return;
    const rect = triggerEl.getBoundingClientRect();
    const mw = popoverEl.offsetWidth || 168;
    const mh = popoverEl.offsetHeight || 280;
    let left = rect.right - mw;
    let top = rect.bottom + 4;
    if (left < 6) left = Math.max(6, rect.left);
    if (left + mw > window.innerWidth - 6) left = Math.max(6, window.innerWidth - mw - 6);
    if (top + mh > window.innerHeight - 6) top = Math.max(6, rect.top - mh - 4);
    popoverEl.style.left = `${Math.round(left)}px`;
    popoverEl.style.top = `${Math.round(top)}px`;
  }

  function selectLocale(locale: Locale): void {
    window.clearTimeout(closeTimer);
    i18n.setLocale(locale);
    onSelect();
    closeTimer = window.setTimeout(() => {
      if (popoverEl.matches(":popover-open")) {
        popoverEl.hidePopover();
      }
    }, 160);
  }

  onMount(() => {
    // Invoker commands fallback: if commandfor isn't natively supported, wire popovertarget
    if (!("commandForElement" in HTMLButtonElement.prototype)) {
      triggerEl.setAttribute("popovertarget", "lang-menu");
    }

    // Native focusgroup fallback for browsers without focusgroup support
    const hasNativeFocusgroup = "focusGroup" in HTMLElement.prototype;
    let onGroupKeydown: ((ev: KeyboardEvent) => void) | null = null;
    if (!hasNativeFocusgroup) {
      groupEl.setAttribute("role", "menu");
      onGroupKeydown = (ev: KeyboardEvent) => {
        if (!["ArrowDown", "ArrowUp", "Home", "End"].includes(ev.key)) return;
        const items = getMenuItems();
        if (items.length === 0) return;
        const cur = items.indexOf(document.activeElement as HTMLButtonElement);
        const next =
          ev.key === "Home"
            ? 0
            : ev.key === "End"
              ? items.length - 1
              : cur < 0
                ? 0
                : (cur + (ev.key === "ArrowUp" ? -1 : 1) + items.length) % items.length;
        ev.preventDefault();
        ev.stopImmediatePropagation();
        items[next]?.focus({ preventScroll: true });
      };
      groupEl.addEventListener("keydown", onGroupKeydown, true);
    }

    const onTriggerPointerDown = () => {
      pointerOpening = true;
    };

    const onTriggerKeyDown = (ev: KeyboardEvent) => {
      if (ev.key === "ArrowDown") {
        ev.preventDefault();
        enterOnOpen = true;
        if (!open) {
          triggerEl.click();
        } else {
          getMenuItems()[0]?.focus({ preventScroll: true });
        }
      } else if (ev.key === "Enter" || ev.key === " ") {
        enterOnOpen = true;
      }
    };

    const onPopoverToggle = (ev: Event) => {
      const te = ev as ToggleEvent;
      open = te.newState === "open";
      if (open) {
        positionFallback();
        if (enterOnOpen && !pointerOpening) {
          const items = getMenuItems();
          const checked = items.find((b) => b.getAttribute("aria-checked") === "true") ?? items[0];
          checked?.focus({ preventScroll: true });
        }
        enterOnOpen = false;
        pointerOpening = false;
      }
    };

    const onMenuKeyDown = (ev: KeyboardEvent) => {
      if (ev.key === "Tab") {
        popoverEl.hidePopover();
      } else if (ev.key === "Escape") {
        ev.stopPropagation();
        popoverEl.hidePopover();
        triggerEl.focus({ preventScroll: true });
      }
    };

    const onDocFocusIn = (ev: FocusEvent) => {
      if (!open) return;
      const t = ev.target as Node | null;
      if (t && !popoverEl.contains(t) && t !== triggerEl) {
        popoverEl.hidePopover();
      }
    };

    triggerEl.addEventListener("pointerdown", onTriggerPointerDown);
    triggerEl.addEventListener("keydown", onTriggerKeyDown);
    popoverEl.addEventListener("toggle", onPopoverToggle);
    popoverEl.addEventListener("keydown", onMenuKeyDown);
    document.addEventListener("focusin", onDocFocusIn);

    return () => {
      window.clearTimeout(closeTimer);
      if (onGroupKeydown) groupEl.removeEventListener("keydown", onGroupKeydown, true);
      triggerEl.removeEventListener("pointerdown", onTriggerPointerDown);
      triggerEl.removeEventListener("keydown", onTriggerKeyDown);
      popoverEl.removeEventListener("toggle", onPopoverToggle);
      popoverEl.removeEventListener("keydown", onMenuKeyDown);
      document.removeEventListener("focusin", onDocFocusIn);
    };
  });
</script>

<button
  bind:this={triggerEl}
  id="lang-trigger"
  type="button"
  aria-haspopup="menu"
  aria-expanded={open}
  {...{ commandfor: "lang-menu", command: "toggle-popover" } as Record<string, string>}
  class={`inline-flex items-center justify-center gap-1 min-w-8 min-h-8 px-2 rounded-md border text-[12.5px] font-medium whitespace-nowrap cursor-pointer select-none focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 motion-safe:transition-colors ${
    open
      ? "border-amber-500/70 bg-amber-500/15 text-amber-100"
      : "border-slate-400/20 bg-transparent text-slate-300 hover:bg-hover hover:text-slate-100"
  }`}
  aria-label={`${i18n.t("btn.lang.tip")} (${i18n.currentOption.nativeLabel})`}
  title={`${i18n.t("btn.lang.tip")} (${i18n.currentOption.nativeLabel})`}
>
  <Globe size={14} aria-hidden="true" />
  <ChevronDown size={12} class={`transition-transform ${open ? "rotate-180" : ""}`} aria-hidden="true" />
</button>
<!-- Placed immediately after trigger so browsers add no implicit aria-details -->
<div
  bind:this={popoverEl}
  id="lang-menu"
  popover="auto"
  class="lang-popover min-w-42 p-1.5 rounded-lg border border-slate-400/25 bg-[#121621] shadow-2xl text-slate-100"
>
  <!-- Nested focusgroup inside popover (Chromium drops focusgroup keyboard nav if placed on popover directly) -->
  <div
    bind:this={groupEl}
    {...{ focusgroup: "menu nomemory" } as Record<string, string>}
    aria-labelledby="lang-trigger"
  >
    <div role="group" aria-label={i18n.t("lang.menuLabel")} class="flex flex-col gap-0.5">
      {#each i18n.options as opt (opt.id)}
        <button
          type="button"
          role="menuitemradio"
          aria-checked={i18n.locale === opt.id}
          class="w-full px-2.5 py-1.5 rounded-md text-left text-[13px] cursor-pointer text-slate-200 hover:bg-hover hover:text-white focus-visible:outline-2 focus-visible:outline-sky-400 aria-checked:text-amber-200 aria-checked:bg-amber-500/10"
          onclick={() => selectLocale(opt.id)}
        >
          <span>{opt.nativeLabel}</span>
        </button>
      {/each}
    </div>
  </div>
</div>
