# Measure diffraction power

Use the native Ludus Editor to measure the share of light that passes through a
mask, such as a screen with a slit.

## Make the two renders

1. In a World viewport, choose **Reference… → Capture images**. Select your
   render graph's linear radiance output.
2. Frame the same flat, uniformly matte receiving surface in both renders. The
   surface must have a constant world Z and fill the image. Keep the light,
   camera, resolution, and receiving surface fixed. Render once with the mask,
   then remove only the mask and render again.
3. After each render completes, select **Save…** and keep the `.luhdr` or
   `.lurgcap` file.

## Measure transmission

Open **Diffraction power**. Select the two files under **Render with mask** and
**Render without mask**. Choose **Pick in viewport** and click the flat
receiving surface used in both renders. Ludus fills **Receiver Z (m)** from the
clicked face. Press Escape to return without changing it. You can also enter its
world Z in metres. Select **Measure transmission**. Ludus uses the receiver
position to account for the area on the surface covered by each pixel.

A result of 50% means the masked render measured half the unmasked render's
light on that surface. The default measurement sums the three linear RGB
channels. Choose a single colour under **More options** if you need to
isolate a channel.

## Compare with a prediction

Open **More options → Comparison** and choose **Enter a prediction** if you
have an independent expected percentage. A prediction of 50% and an allowed
difference of one percentage point passes from 49% to 51%. Choose one of the
Gaussian models if your setup uses a centred Gaussian beam and the
corresponding thin absorbing mask.

To see where light lands differently, add a **Reference pattern (optional)**.
Use an independent diffraction capture of the masked scene from the same
camera and resolution. Orange shows excess light and blue shows a deficit.
Matching totals can still produce a visible heatmap.
