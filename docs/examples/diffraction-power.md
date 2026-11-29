# Measure diffraction power

Use the native Ludus Editor to check how much light passes through a mask. You
can also compare where the light lands against a known pattern.

## Try the practice captures

Open **Reference…** from a World viewport, choose **Diffraction power**, and
select **Practice…**. The window uses its own synthetic captures and works
offline. Choose **Tutorial…** to read this guide in the Editor.

1. Select **Measure transmission**. The
   unmasked capture sets the baseline. The masked capture has half as much light
   in total, so **Measured 50%** matches the 50% prediction.
2. Select **Try a 60% prediction**. The measured value is still 50%. With a
   1% allowance, the measurement is outside tolerance.
3. Select **Show where the light lands** to return to the 50% prediction and
   compare with the practice reference pattern. The totals agree,
   but the heatmap is orange on the left and blue on the right. The masked
   capture has more light than expected on the left and less on the right. A
   matching total can hide a difference in where the light lands.

## Measure your own captures

Return to **Diffraction power** outside the practice window. Use **Capture
images** to save two completed `.luhdr` or `.lurgcap` captures of the radiance
output from your render graph. Keep the light source, camera, resolution, and
flat matte receiving surface fixed. Remove only the mask for the baseline
render. The receiving surface must fill both frames and lie in the world XY
plane.

- Load the captures into **Render with mask** and **Render without mask**.
- Enter the receiving surface’s **Receiver position (world Z)** in metres and
  choose a **Light colour (RGB)** channel that has light in the baseline.
- Under **How to predict power**, use **Enter a percentage** if you have an
  independent prediction. Choose a Gaussian model if your setup uses a centred
  Gaussian beam and the corresponding thin absorbing mask.
- Set **Allowed difference** for your check. With an entered prediction of 50%
  and a 1% allowance, measurements from 49% to 51% of unmasked power pass.
- To see a heatmap, add a matching **Reference pattern** from an independent
  diffraction render of the masked scene.
