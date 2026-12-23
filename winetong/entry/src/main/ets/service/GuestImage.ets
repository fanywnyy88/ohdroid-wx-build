// Single source for the guest disk image name in the app files directory.
// The native worker creates it from the packaged seed on first start; the
// settings reset action deletes it so the next start seeds a fresh guest.
// The media build contract pins the name (winetong/scripts/stage.sh).
export const GUEST_IMAGE_FILE: string = 'winetong-ubuntu-26.04-wine11-direct-amd64.img';
export const GUEST_IMAGE_LOCK_FILE: string = GUEST_IMAGE_FILE + '.lock';
