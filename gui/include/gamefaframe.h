// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Gamefa: the game's picture given to the Gamefa app on this PC in shared memory, when it asks for it, so that it
// doesn't have to read it off the window or the screen.
#pragma once

struct AVFrame;

/** Before the first frame: says that this window gives its picture. */
void gamefa_frame_open();
/** One decoded frame, not yet given to the renderer. mode: 0 fitted into the window, 1 stretched, 2 filling it, 3 other. */
void gamefa_frame_share(const AVFrame *frame, int mode);
