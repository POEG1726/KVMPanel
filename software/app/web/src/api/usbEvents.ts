type Listener = () => void;
const listeners = new Set<Listener>();

/** Fired when the server pushes a `usb_passthrough` message on /api/ws; the section re-reads GET /api/usb/passthrough. */
export function emitUsbPassthrough(): void {
  [...listeners].forEach((l) => l());
}

export function onUsbPassthrough(l: Listener): () => void {
  listeners.add(l);
  return () => void listeners.delete(l);
}
