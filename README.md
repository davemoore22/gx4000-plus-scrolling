A wee program to show how to implement a GX4000/Plus 8-way Scroll with a static Mode 1 HUD using CPCTeleraNext

**In C, with no assembly!**

Cursor Keys/Joypad to scroll.

Some CRTC hackery to make the screen 64-bytes wide (for ease of use) but 248 scanlines tall.
With Mode 0 grid at the top, and a Mode 1 HUD with current world coordinates at the bottom. 

**Use Cursor Keys/Joypad to scroll. **

The Scroll is adjustable, currently the horizontal scroll is 1 mode 0 byte and the vertical scroll is 2 scanlines.

Keeps the ASIC paged in, code is at 1000h; the bottom HUD is at 8000h, and the normal screen is at C000h. Firmware disabled. 

Released to the Public Domain.

<img width="1254" height="902" alt="image" src="https://github.com/user-attachments/assets/8a3d5048-6796-4141-993a-e2dc66656203" />
