# Measure diffraction power

Use the native Ludus Editor to measure the share of light that passes through a
mask, such as a screen with a slit.

## Capture and measure

1. In the World viewport, frame a flat, matte surface that catches the light.
   It must have a constant world Z and fill the image. Open
   **Reference… → Diffraction power**.
2. Click **Pick mask** beside **Light blocker**, then click a solid part of
   the mesh that blocks the light, such as the plate around a slit. The mesh
   name appears in the panel.
3. Click **Pick in viewport** beside **Receiving surface**, then click the
   flat face that catches the light. Ludus fills in that face’s world Z in
   metres, which you can also enter directly. Escape cancels a pick.
4. Click **Measure transmission**. Ludus captures both versions with one
   frozen camera, scene and render configuration. It omits the selected mesh
   from the second capture, leaves the World intact, and measures the result.

## Use existing captures

Open **Load existing captures** and use **Load file…** on each row to choose a
matching pair of completed `.luhdr` or `.lurgcap` captures. Pick the receiving
surface and click **Measure transmission**. For a manually prepared pair, **Optional settings → Capture
inputs separately** reveals the individual capture buttons. Keep the camera,
light, receiver and render settings fixed and remove only the mask for the
second capture.

**Capture settings** opens the source, output, and sample settings. Captures
made here stay in this window for the session. Use **Capture images → Save…**
to keep the most recent capture as a file. Ludus uses the receiver position to
account for the area on the surface covered by each pixel.

A result of 50% means the masked render measured half the unmasked render's
light on that surface. The default measurement sums the three linear RGB
channels. Choose a single colour under **Optional settings** if you need to
isolate a channel.

## Compare with a prediction

Open **Optional settings → Comparison** and choose **Enter a prediction** if you
have an independent expected percentage. A prediction of 50% and an allowed
difference of one percentage point passes from 49% to 51%. Choose one of the
Gaussian models if your setup uses a centred Gaussian beam and the
corresponding thin absorbing mask.

To see where light lands differently, add a **Reference pattern (optional)**.
Use an independent diffraction capture of the masked scene from the same
camera and resolution. Orange shows excess light and blue shows a deficit.
Matching totals can still produce a visible heatmap.
