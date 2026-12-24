import type { Attachment } from "svelte/attachments";

export interface ModalDialogOptions {
  /** Trigger button element (or getter) used for Invoker Commands fallback (`command="show-modal"`). */
  trigger?: HTMLButtonElement | null | (() => HTMLButtonElement | null | undefined);
  /** Optional callback invoked when the dialog fires its `close` event. */
  onClose?: () => void;
}

function resolveTrigger(options?: ModalDialogOptions): HTMLButtonElement | null {
  const trigger = options?.trigger;
  if (typeof trigger === "function") return trigger() ?? null;
  return trigger ?? null;
}

/**
 * Svelte 5 attachment centralizing progressive-enhancement `<dialog>` modal boilerplate:
 * - Invoker Commands (`command="show-modal"` / `commandfor`) click fallback
 * - `returnValue` reset on open and close so stale form values never leak
 * - `closedby="any"` light-dismiss backdrop click fallback
 */
export function modalDialog(options?: ModalDialogOptions): Attachment<HTMLDialogElement> {
  return (dialogEl) => {
    const hasInvokers =
      typeof HTMLButtonElement !== "undefined" && "commandForElement" in HTMLButtonElement.prototype;
    const hasClosedBy = typeof HTMLDialogElement !== "undefined" && "closedBy" in HTMLDialogElement.prototype;

    const triggerEl = resolveTrigger(options);
    const onFallbackClick = () => {
      if (!dialogEl.open) {
        dialogEl.returnValue = "";
        dialogEl.showModal();
      }
    };
    if (!hasInvokers && triggerEl) {
      triggerEl.addEventListener("click", onFallbackClick);
    }

    const onClose = () => {
      dialogEl.returnValue = "";
      options?.onClose?.();
    };
    dialogEl.addEventListener("close", onClose);

    let pressedOutside = false;
    const isOutside = (ev: PointerEvent): boolean => {
      const r = dialogEl.getBoundingClientRect();
      return ev.clientX < r.left || ev.clientX > r.right || ev.clientY < r.top || ev.clientY > r.bottom;
    };
    const onPointerDown = (ev: PointerEvent) => {
      pressedOutside = isOutside(ev);
    };
    const onPointerUp = (ev: PointerEvent) => {
      if (pressedOutside && isOutside(ev)) {
        dialogEl.close();
      }
      pressedOutside = false;
    };
    if (!hasClosedBy) {
      dialogEl.addEventListener("pointerdown", onPointerDown);
      dialogEl.addEventListener("pointerup", onPointerUp);
    }

    return () => {
      if (!hasInvokers && triggerEl) {
        triggerEl.removeEventListener("click", onFallbackClick);
      }
      dialogEl.removeEventListener("close", onClose);
      if (!hasClosedBy) {
        dialogEl.removeEventListener("pointerdown", onPointerDown);
        dialogEl.removeEventListener("pointerup", onPointerUp);
      }
    };
  };
}
