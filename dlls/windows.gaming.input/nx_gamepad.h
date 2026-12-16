/* Switch pad readings for Wine's Gamepad and RawGameController.
 * Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
#ifndef __WINE_WGI_NX_GAMEPAD_H
#define __WINE_WGI_NX_GAMEPAD_H

static inline double nx_wgi_axis( SHORT value )
{
    /* Preserve exact centre and both endpoints of the asymmetric SHORT range. */
    return 0.5 + value / (value < 0 ? 65536. : 65534.);
}

static inline void nx_wgi_map( const XINPUT_GAMEPAD *pad, struct WineGameControllerState *out, UINT64 timestamp )
{
    static const WORD buttons[] =
    {
        XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
        XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_BACK,
        XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB
    };
    /* XInput's low nibble is U,D,L,R. WGI uses centre, then clockwise from up. */
    static const BYTE hat[16] = {0, 1, 5, 0, 7, 8, 6, 0, 3, 2, 4, 0, 0, 0, 0, 0};
    unsigned int i;

    memset( out, 0, sizeof(*out) );
    out->timestamp = timestamp;
    for (i = 0; i < ARRAY_SIZE(buttons); ++i) out->buttons[i] = !!(pad->wButtons & buttons[i]);
    out->switches[0] = hat[pad->wButtons & 15];
    /* Use the same axis order as data_format_xusb and gamepad_GetCurrentReading. */
    out->axes[0] = nx_wgi_axis( pad->sThumbLY );
    out->axes[1] = nx_wgi_axis( pad->sThumbLX );
    out->axes[2] = nx_wgi_axis( pad->sThumbRY );
    out->axes[3] = nx_wgi_axis( pad->sThumbRX );
    out->axes[4] = pad->bLeftTrigger / 255.;
    out->axes[5] = pad->bRightTrigger / 255.;
}

#endif
